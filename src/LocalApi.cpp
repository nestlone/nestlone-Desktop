#include <winsock2.h>
#include <ws2tcpip.h>
#include "LocalApi.h"
#include "BoxModel.h"
#include "ApiJson.h"
#include <bcrypt.h>
#include <wincrypt.h>
#include <commctrl.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <future>
#include <cstdio>
#pragma comment(lib,"ws2_32.lib")
#pragma comment(lib,"bcrypt.lib")
#pragma comment(lib,"crypt32.lib")

namespace nestlone {
namespace {
constexpr wchar_t ApiClass[]=L"nestlone-D.LocalApi",ApiPageClass[]=L"nestlone-D.ApiPage";
constexpr int Enable=401,Endpoint=402,Port=403,Apply=404,Secret=405,Reset=406,Copy=407,Status=408,Help=409;
struct Config {bool enabled=false;unsigned port=23189;std::string token;};
Config config;
HWND apiWindow=nullptr,apiPage=nullptr;
SOCKET listener=INVALID_SOCKET;
std::thread worker;
std::atomic<bool> stopping=false;
bool winsock=false,configValid=true;
std::wstring lastError;
#ifdef DESKBOX_TESTING
std::filesystem::path testConfig;
#endif
struct Call {
    std::string method,path,body;
    ApiResponse result;
    std::mutex mutex;std::condition_variable ready;
    bool done=false,canceled=false;
};
std::mutex queueMutex;
std::deque<std::shared_ptr<Call>> calls;
std::filesystem::path ConfigPath() {
#ifdef DESKBOX_TESTING
    if(!testConfig.empty())return testConfig;
#endif
    return std::filesystem::path(LayoutPath()).parent_path()/L"api.config";
}
bool GenerateToken(std::string& token) {
    unsigned char bytes[32]{};
    if(BCryptGenRandom(nullptr,bytes,sizeof(bytes),BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)return false;
    const char hex[]="0123456789abcdef";token.clear();
    for(unsigned char b:bytes){token+=hex[b>>4];token+=hex[b&15];}return true;
}
bool SaveConfig() {
    const std::string data=(config.enabled?"1\n":"0\n")+std::to_string(config.port)+"\n"+config.token;
    DATA_BLOB raw{static_cast<DWORD>(data.size()),reinterpret_cast<BYTE*>(const_cast<char*>(data.data()))},encrypted{};
    if(!CryptProtectData(&raw,L"nestlone-D local API",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&encrypted))return false;
    const auto path=ConfigPath();const auto temp=path.wstring()+L".tmp";
    std::ofstream out(temp,std::ios::binary|std::ios::trunc);
    out.write(reinterpret_cast<char*>(encrypted.pbData),encrypted.cbData);out.flush();const bool good=out.good();out.close();
    LocalFree(encrypted.pbData);
    return good&&MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
}
bool LoadConfig() {
    config=Config{};
    std::ifstream in(ConfigPath(),std::ios::binary);
    if(!in)return GetFileAttributesW(ConfigPath().c_str())==INVALID_FILE_ATTRIBUTES&&GenerateToken(config.token);
    in.seekg(0,std::ios::end);const auto length=in.tellg();if(length<=0||length>4096)return false;in.seekg(0);
    std::string bytes(static_cast<size_t>(length),'\0');in.read(bytes.data(),static_cast<std::streamsize>(length));if(!in)return false;
    DATA_BLOB raw{static_cast<DWORD>(bytes.size()),reinterpret_cast<BYTE*>(bytes.data())},decrypted{};
    if(!CryptUnprotectData(&raw,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&decrypted))return false;
    const std::string text(reinterpret_cast<char*>(decrypted.pbData),decrypted.cbData);LocalFree(decrypted.pbData);
    const auto line=text.find('\n',2);if(text.size()<3||text[1]!='\n'||(text[0]!='0'&&text[0]!='1')||line==std::string::npos)return false;
    unsigned port=0;auto parsed=std::from_chars(text.data()+2,text.data()+line,port);
    if(parsed.ec!=std::errc{}||parsed.ptr!=text.data()+line||port<1024||port>65535)return false;
    std::string token=text.substr(line+1);
    if(token.size()!=64||token.find_first_not_of("0123456789abcdef")!=std::string::npos)return false;
    config={text[0]=='1',port,std::move(token)};return true;
}
std::wstring Address(){return L"http://127.0.0.1:"+std::to_wstring(config.port);}
std::string Lower(std::string text){for(char& c:text)if(c>='A'&&c<='Z')c+=32;return text;}
std::string Trim(std::string text){const auto begin=text.find_first_not_of(" \t");if(begin==std::string::npos)return {};const auto end=text.find_last_not_of(" \t");return text.substr(begin,end-begin+1);}
struct Request {std::string method,path,body;};
ApiResponse Failure(int status,const char* code){return {status,std::string("{\"error\":\"")+code+"\"}"};}
bool SecureEquals(const std::string& a,const std::string& b) {
    if(a.size()!=b.size())return false;
    unsigned char difference=0;for(size_t i=0;i<a.size();++i)difference|=static_cast<unsigned char>(a[i]^b[i]);return difference==0;
}
ApiResponse ReadRequest(SOCKET client,Request& request,const Config& settings) {
    std::string bytes;char buffer[2048];const ULONGLONG deadline=GetTickCount64()+3000;
    size_t separator=std::string::npos;
    while((separator=bytes.find("\r\n\r\n"))==std::string::npos) {
        if(stopping||GetTickCount64()>deadline)return Failure(408,"request_timeout");
        int size=recv(client,buffer,sizeof(buffer),0);if(size<=0)return Failure(400,"incomplete_request");bytes.append(buffer,size);
        if(bytes.size()>24576)return Failure(413,"request_too_large");
        if(bytes.find("\r\n\r\n")==std::string::npos&&bytes.size()>8192)return Failure(431,"headers_too_large");
    }
    if(separator>8192)return Failure(431,"headers_too_large");
    const auto first=bytes.find("\r\n");if(first==std::string::npos)return Failure(400,"invalid_request");
    const std::string line=bytes.substr(0,first);const auto one=line.find(' '),two=line.find(' ',one==std::string::npos?0:one+1);
    if(one==std::string::npos||two==std::string::npos||line.substr(two+1)!="HTTP/1.1")return Failure(400,"invalid_request_line");
    request.method=line.substr(0,one);request.path=line.substr(one+1,two-one-1);
    if(request.path.empty()||request.path[0]!='/'||request.path.find_first_of("?#%")!=std::string::npos)return Failure(400,"invalid_path");
    std::map<std::string,std::string> headers;
    for(size_t at=first+2;at<separator;) {
        size_t end=bytes.find("\r\n",at),colon=bytes.find(':',at);
        if(end==std::string::npos||colon==std::string::npos||colon>=end||bytes[at]==' '||bytes[at]=='\t')return Failure(400,"invalid_headers");
        std::string key=Lower(bytes.substr(at,colon-at));
        if(key.empty()||key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_")!=std::string::npos||headers.count(key))return Failure(400,"invalid_headers");
        std::string value=Trim(bytes.substr(colon+1,end-colon-1));
        for(unsigned char c:value)if(c<32&&c!='\t')return Failure(400,"invalid_headers");
        headers.emplace(std::move(key),std::move(value));at=end+2;
    }
    const std::string port=std::to_string(settings.port);
    if(headers["host"]!="127.0.0.1:"+port&&headers["host"]!="localhost:"+port)return Failure(403,"invalid_host");
    if(headers.count("origin")||(headers.count("sec-fetch-site")&&headers["sec-fetch-site"]!="none"))return Failure(403,"browser_requests_not_allowed");
    if(!SecureEquals(headers["authorization"],"Bearer "+settings.token))return Failure(401,"unauthorized");
    if(headers.count("transfer-encoding"))return Failure(400,"unsupported_transfer");
    if(headers.count("expect")&&Lower(headers["expect"])!="100-continue")return Failure(417,"unsupported_expectation");
    size_t length=0;
    if(headers.count("content-length")) {
        const auto& value=headers["content-length"];auto result=std::from_chars(value.data(),value.data()+value.size(),length);
        if(value.empty()||result.ec!=std::errc{}||result.ptr!=value.data()+value.size())return Failure(400,"invalid_content_length");
    }
    if(length>16384)return Failure(413,"body_too_large");
    if((request.method=="POST"||request.method=="PATCH")&&Lower(Trim(headers["content-type"].substr(0,headers["content-type"].find(';'))))!="application/json")return Failure(415,"application_json_required");
    // Windows PowerShell / .NET may wait for this response before sending a POST body.
    if(headers.count("expect")&&bytes.size()-separator-4<length) {
        const std::string interim="HTTP/1.1 100 Continue\r\n\r\n";
        size_t sent=0;
        while(sent<interim.size()) {
            int count=send(client,interim.data()+sent,static_cast<int>(interim.size()-sent),0);
            if(count<=0)return Failure(400,"connection_closed");sent+=count;
        }
    }
    while(bytes.size()-separator-4<length) {
        if(stopping||GetTickCount64()>deadline)return Failure(408,"request_timeout");
        int size=recv(client,buffer,static_cast<int>((std::min)(sizeof(buffer),length-(bytes.size()-separator-4))),0);
        if(size<=0)return Failure(400,"incomplete_body");bytes.append(buffer,size);
    }
    request.body=bytes.substr(separator+4,length);
    if((request.method=="GET"||request.method=="DELETE")&&!request.body.empty())return Failure(400,"unexpected_body");
    return {0,{}};
}
ApiResponse Dispatch(const Request& request) {
    auto call=std::make_shared<Call>();call->method=request.method;call->path=request.path;call->body=request.body;
    {std::lock_guard lock(queueMutex);calls.push_back(call);}
    if(!PostMessageW(apiWindow,WM_APP,0,0)){std::lock_guard lock(call->mutex);call->canceled=true;return Failure(503,"service_unavailable");}
    std::unique_lock lock(call->mutex);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(!call->done&&!stopping&&std::chrono::steady_clock::now()<deadline)call->ready.wait_for(lock,std::chrono::milliseconds(50));
    if(call->done)return call->result;
    call->canceled=true;return Failure(503,"service_busy_retry_same_request_id");
}
void Serve(SOCKET socket,Config settings) {
    while(!stopping) {
        fd_set readable;FD_ZERO(&readable);FD_SET(socket,&readable);timeval wait{0,200000};
        if(select(0,&readable,nullptr,nullptr,&wait)<=0)continue;
        SOCKET client=accept(socket,nullptr,nullptr);if(client==INVALID_SOCKET)continue;
        DWORD timeout=750;setsockopt(client,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
        setsockopt(client,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
        Request request;ApiResponse response;
        try {response=ReadRequest(client,request,settings);if(!response.status)response=Dispatch(request);}
        catch(...){response=Failure(500,"internal_error");}
        std::string message="HTTP/1.1 "+std::to_string(response.status)+" "+(response.status<400?"OK":"Error")+
            "\r\nContent-Type: application/json; charset=utf-8\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\nContent-Length: "+std::to_string(response.body.size())+"\r\n\r\n"+response.body;
        size_t sent=0;while(sent<message.size()&&!stopping){int size=send(client,message.data()+sent,static_cast<int>(message.size()-sent),0);if(size<=0)break;sent+=size;}
        shutdown(client,SD_BOTH);closesocket(client);
    }
}
void Stop() {
    stopping=true;if(worker.joinable())worker.join();
    if(listener!=INVALID_SOCKET){closesocket(listener);listener=INVALID_SOCKET;}
    if(winsock){WSACleanup();winsock=false;}
    {std::lock_guard lock(queueMutex);calls.clear();}
}
bool Start() {
    if(listener!=INVALID_SOCKET)return true;
    if(!configValid||config.token.size()!=64){lastError=L"配置不可用，请重置密钥后重试。";return false;}
    WSADATA data{};if(WSAStartup(MAKEWORD(2,2),&data)){lastError=L"无法初始化本机网络。";return false;}
    winsock=true;listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    BOOL exclusive=TRUE;
    if(listener==INVALID_SOCKET||setsockopt(listener,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<char*>(&exclusive),sizeof(exclusive))==SOCKET_ERROR){Stop();lastError=L"无法创建本机接口。";return false;}
    sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);address.sin_port=htons(static_cast<u_short>(config.port));
    if(bind(listener,reinterpret_cast<sockaddr*>(&address),sizeof(address))==SOCKET_ERROR||listen(listener,4)==SOCKET_ERROR){Stop();lastError=L"端口被占用或无法监听，请更换端口。";return false;}
    if(!config.port){int size=sizeof(address);getsockname(listener,reinterpret_cast<sockaddr*>(&address),&size);config.port=ntohs(address.sin_port);}
    stopping=false;
    try {worker=std::thread(Serve,listener,config);}catch(...){Stop();lastError=L"无法启动接口线程。";return false;}
    lastError.clear();return true;
}
void UpdatePage(const std::wstring& feedback={}) {
    if(!apiPage)return;
    for(int id:{Enable,Port,Apply,Copy})EnableWindow(GetDlgItem(apiPage,id),configValid&&apiWindow);
    SendDlgItemMessageW(apiPage,Enable,BM_SETCHECK,config.enabled?BST_CHECKED:BST_UNCHECKED,0);
    SetDlgItemTextW(apiPage,Endpoint,Address().c_str());
    SetDlgItemTextW(apiPage,Port,std::to_wstring(config.port).c_str());
    std::wstring key;api::Wide(config.token,key);SetDlgItemTextW(apiPage,Secret,key.c_str());
    SetDlgItemTextW(apiPage,Copy,listener==INVALID_SOCKET?L"启用并复制给 AI":L"复制给 AI");
    const auto status=!feedback.empty()?feedback:!lastError.empty()?lastError:listener==INVALID_SOCKET?L"接口已关闭，不监听端口。":L"已启用 · 仅允许本机访问 · 需要密钥验证";
    SetDlgItemTextW(apiPage,Status,status.c_str());
}
bool EnableService(HWND owner) {
    if(!Start()){UpdatePage();return false;}
    const bool previous=config.enabled;config.enabled=true;
    if(!SaveConfig()){Stop();config.enabled=previous;lastError=L"配置保存失败，请检查数据目录是否可写。";UpdatePage();MessageBoxW(owner,lastError.c_str(),L"API 接口",MB_OK|MB_ICONERROR);return false;}
    UpdatePage();return true;
}
std::wstring Instructions() {
    std::wstring token;api::Wide(config.token,token);
    return L"请把 nestlone-D 作为本机待办提醒工具。仅支持能够执行本机 HTTP 请求的 AI 客户端；云端服务器、网页聊天和沙箱无法访问我的电脑，请勿声称已连接。不要尝试开放公网、安装代理或修改防火墙。\r\n\r\n"
        L"Base URL: "+Address()+L"\r\nAuthorization: Bearer "+token+L"\r\nContent-Type: application/json; charset=utf-8\r\n\r\n"
        L"先发送 GET /v1/health 验证连接，返回 server_time（UTC）和 utc_offset_minutes。根据实际时间解释相对日期；含糊的提醒时间先询问我。所有请求均须带 Authorization。\r\n"
        L"接口：GET /v1/todos 列出待办；GET /v1/todos/{id} 查询一条；POST /v1/todos 创建；PATCH /v1/todos/{id} 修改 title、remind_at 或 completed；DELETE /v1/todos/{id} 删除（须有我的明确要求）。\r\n"
        L"创建 JSON：{\"title\":\"待办内容\",\"remind_at\":\"2030-01-01T09:00:00+08:00\",\"request_id\":\"8e0a4a9e-2bb4-4517-bb8c-0ec4c29b0c8e\"}。示例仅为格式示意，必须替换为我要求的未来时间，并为每条新任务重新生成 UUID。时间必须使用带时区的 RFC3339 格式（含秒）；内容最多1000字。\r\n"
        L"request_id 只能含英文字母、数字、连字符、下划线，最多64字符。每条新任务使用新值，重试同一任务必须保持同一个 request_id、title 和 remind_at，防止重复创建。\r\n"
        L"完成 JSON：{\"completed\":true}。成功创建返回 HTTP 201，幂等重试返回200；请检查返回的 id、title 和 remind_at，再向我确认。失败应说明原因，不要声称已设置成功。401 表示密钥错误；409 表示冲突；503 请稍后重试。\r\n\r\n"
        L"程序需要保持运行，提醒会在桌面顶部显示并等待手动关闭。此密钥能访问待办内容，只保存在本机工具配置中，不要输出到公开日志、仓库或分享给第三方。如果无法执行本机请求，明确说明限制，给我本机运行命令，不要假装已配置好。\r\n\r\n"
        L"PowerShell 连接示例：\r\n$headers = @{ Authorization = 'Bearer "+token+L"' }\r\nInvoke-RestMethod -Uri '"+Address()+L"/v1/health' -Headers $headers\r\n"
        L"创建时用 ConvertTo-Json 生成请求体，再用 [System.Text.Encoding]::UTF8.GetBytes($json) 编码，通过 Invoke-RestMethod -Method Post -ContentType 'application/json; charset=utf-8' 提交到 /v1/todos。";
}
bool Clipboard(HWND owner,const std::wstring& text) {
    HGLOBAL memory=GlobalAlloc(GMEM_MOVEABLE,(text.size()+1)*sizeof(wchar_t));if(!memory)return false;
    void* data=GlobalLock(memory);if(!data){GlobalFree(memory);return false;}
    memcpy(data,text.c_str(),(text.size()+1)*sizeof(wchar_t));GlobalUnlock(memory);
    if(!OpenClipboard(owner)){GlobalFree(memory);return false;}
    const bool copied=EmptyClipboard()&&SetClipboardData(CF_UNICODETEXT,memory)!=nullptr;
    CloseClipboard();if(!copied)GlobalFree(memory);return copied;
}
LRESULT CALLBACK ApiPageProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg==WM_SIZE) {
        const int w=LOWORD(lp),h=HIWORD(lp);
        auto place=[&](int id,int x,int y,int width,int height){SetWindowPos(GetDlgItem(hwnd,id),nullptr,x,y,(std::max)(20,width),height,SWP_NOZORDER|SWP_NOACTIVATE);};
        place(Status,0,80,w,40);place(Endpoint,0,146,w,30);place(Port,0,214,100,30);place(Apply,112,214,100,30);
        place(Secret,0,282,w-112,30);place(Reset,w-100,282,100,30);place(Copy,0,332,w,38);place(Help,0,386,w,(std::max)(70,h-386));return 0;
    }
    if(msg==WM_COMMAND&&HIWORD(wp)==BN_CLICKED) {
        switch(LOWORD(wp)) {
        case Enable:
            if(SendDlgItemMessageW(hwnd,Enable,BM_GETCHECK,0,0)==BST_CHECKED)EnableService(hwnd);
            else {const bool previous=config.enabled;config.enabled=false;if(SaveConfig()){Stop();lastError.clear();}else {config.enabled=previous;lastError=L"配置保存失败，未更改接口状态。";}UpdatePage();}return 0;
        case Apply: {
            BOOL valid=FALSE;const UINT port=GetDlgItemInt(hwnd,Port,&valid,FALSE);
            if(!valid||port<1024||port>65535){UpdatePage(L"端口范围为 1024–65535。");return 0;}
            const unsigned previous=config.port;const bool running=listener!=INVALID_SOCKET;Stop();config.port=port;
            if(!SaveConfig()){config.port=previous;lastError=L"端口保存失败。";if(running)Start();}
            else if(config.enabled)Start();UpdatePage();return 0;
        }
        case Reset: {
            if(MessageBoxW(hwnd,L"重置密钥后，之前复制给 AI 的配置将失效。继续？",L"重置 API 密钥",MB_YESNO|MB_ICONQUESTION)!=IDYES)return 0;
            const Config previous=config;const bool running=listener!=INVALID_SOCKET;Stop();
            if(!GenerateToken(config.token)||!SaveConfig()){config=previous;if(running)Start();UpdatePage(L"密钥重置失败，保留原配置。");return 0;}
            configValid=true;if(config.enabled)Start();UpdatePage();return 0;
        }
        case Copy:
            if(!EnableService(hwnd))return 0;
            UpdatePage(Clipboard(hwnd,Instructions())?L"已复制（含访问密钥），请仅发送给可信的本机 AI。":L"复制失败，请稍后重试。");return 0;
        }
    }
    if(msg==WM_CTLCOLORSTATIC||msg==WM_CTLCOLOREDIT) {
        SetTextColor(reinterpret_cast<HDC>(wp),RGB(40,40,44));SetBkColor(reinterpret_cast<HDC>(wp),RGB(255,255,255));
        return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
    }
    if(msg==WM_DESTROY){apiPage=nullptr;return 0;}
    return DefWindowProcW(hwnd,msg,wp,lp);
}
LRESULT CALLBACK ApiProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg==WM_APP) {
        std::deque<std::shared_ptr<Call>> pending;{std::lock_guard lock(queueMutex);pending.swap(calls);}
        for(auto& call:pending) {
            std::lock_guard lock(call->mutex);if(call->canceled)continue;
            try {call->result=HandleTodoApi(call->method,call->path,call->body);}catch(...){call->result=Failure(500,"internal_error");}
            call->done=true;call->ready.notify_one();
        }return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
void RegisterApiClass(const wchar_t* name,WNDPROC proc) {
    WNDCLASSW wc{};wc.hInstance=GetModuleHandleW(nullptr);wc.lpfnWndProc=proc;wc.lpszClassName=name;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hbrBackground=static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));RegisterClassW(&wc);
}
}
void InitializeLocalApi(HWND owner) {
    if(apiWindow)return;
    RegisterApiClass(ApiClass,ApiProc);RegisterApiClass(ApiPageClass,ApiPageProc);
    configValid=LoadConfig();if(!configValid){config=Config{};lastError=L"配置无法读取，接口已停用。请重置密钥恢复。";}
    apiWindow=CreateWindowExW(0,ApiClass,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    (void)owner;
    if(apiWindow&&config.enabled)Start();
}
void ShutdownLocalApi() {
    Stop();if(apiWindow){DestroyWindow(apiWindow);apiWindow=nullptr;}
}
HWND CreateApiPage(HWND parent,HFONT font) {
    RegisterApiClass(ApiPageClass,ApiPageProc);
    apiPage=CreateWindowExW(WS_EX_CONTROLPARENT,ApiPageClass,L"",WS_CHILD|WS_CLIPCHILDREN,178,28,330,500,parent,nullptr,GetModuleHandleW(nullptr),nullptr);
    auto add=[&](const wchar_t* cls,const wchar_t* text,DWORD style,int id,int x,int y,int w,int h) {
        HWND control=CreateWindowW(cls,text,WS_CHILD|WS_VISIBLE|style,x,y,w,h,apiPage,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),nullptr,nullptr);
        SendMessageW(control,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);return control;
    };
    add(L"STATIC",L"API 接口",0,0,0,0,250,28);
    add(L"BUTTON",L"启用本机 API",WS_TABSTOP|BS_AUTOCHECKBOX,Enable,0,40,220,30);
    add(L"STATIC",L"",0,Status,0,80,330,40);
    add(L"STATIC",L"本机地址",0,0,0,124,220,20);
    add(L"EDIT",L"",ES_READONLY|ES_AUTOHSCROLL|WS_TABSTOP,Endpoint,0,146,330,30);
    add(L"STATIC",L"监听端口",0,0,0,192,220,20);
    HWND port=add(L"EDIT",L"",WS_BORDER|WS_TABSTOP|ES_NUMBER|ES_AUTOHSCROLL,Port,0,214,100,30);SendMessageW(port,EM_SETLIMITTEXT,5,0);
    add(L"BUTTON",L"应用端口",WS_TABSTOP,Apply,112,214,100,30);
    add(L"STATIC",L"访问密钥",0,0,0,260,220,20);
    add(L"EDIT",L"",ES_READONLY|ES_PASSWORD|ES_AUTOHSCROLL|WS_TABSTOP,Secret,0,282,218,30);
    add(L"BUTTON",L"重置密钥",WS_TABSTOP,Reset,230,282,100,30);
    add(L"BUTTON",L"复制给 AI",WS_TABSTOP,Copy,0,332,330,38);
    add(L"STATIC",L"复制内容包含访问密钥和完整调用说明。仅供能执行本机工具的 AI 使用，云端聊天无法直接连接。\r\n\r\n默认关闭；不开放局域网或公网。程序运行时接口才可用。",0,Help,0,386,330,110);
    UpdatePage();return apiPage;
}
#ifdef DESKBOX_TESTING
bool RunLocalApiRegressionChecks() {
    if(apiWindow||worker.joinable())return false;
    bool ok=true;
    auto check=[&](bool passed,const char* message){printf("%s API %s\n",passed?"PASS":"FAIL",message);ok=passed&&ok;};
    api::Object object;
    check(api::Parse("{\"title\":\"\\u4e2d\\u6587\\ud83d\\ude80\",\"completed\":true}",object),"decodes escaped Chinese and emoji");
    check(!api::Parse("{\"title\":\"x\",\"title\":\"y\"}",object)&&!api::Parse("{\"title\":\"\\ud800\"}",object)&&
        !api::Parse("{\"title\":{}}",object)&&!api::Parse("{\"title\":\"x\"} trailing",object)&&!api::Parse("{\"title\":\"\xff\"}",object),
        "rejects duplicate keys, surrogates, nesting, trailing text and invalid UTF-8");
    uint64_t one=0,two=0;
    check(api::Time(L"2030-01-01T09:00:00+08:00",one)&&api::Time(L"2030-01-01T01:00:00Z",two)&&one==two&&
        !api::Time(L"2030-02-30T09:00:00+08:00",one)&&!api::Time(L"2030-01-01T09:00:00",one)&&
        !api::Time(L"2030-01-01T09:00:00+15:00",one),"validates explicit timezones and calendar dates");
    testConfig=std::filesystem::absolute(L"build/api-regression.config");
    std::error_code ec;std::filesystem::remove(testConfig,ec);
    WSADATA sockets{};if(WSAStartup(MAKEWORD(2,2),&sockets))return false;
    InitializeLocalApi(nullptr);
    check(apiWindow&&!config.enabled&&listener==INVALID_SOCKET&&config.token.size()==64,"defaults to disabled with a random token");
    config.port=0;config.enabled=true;
    check(Start(),"starts an exclusively bound loopback listener");
    if(listener==INVALID_SOCKET){ShutdownLocalApi();WSACleanup();testConfig.clear();return false;}
    sockaddr_in bound{};int boundSize=sizeof(bound);
    getsockname(listener,reinterpret_cast<sockaddr*>(&bound),&boundSize);
    check(ntohl(bound.sin_addr.s_addr)==INADDR_LOOPBACK,"binds only 127.0.0.1");
    SOCKET collision=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    check(bind(collision,reinterpret_cast<sockaddr*>(&bound),sizeof(bound))==SOCKET_ERROR,"prevents another listener sharing the port");closesocket(collision);
    const std::string originalToken=config.token;
    check(SaveConfig(),"persists protected configuration");
    {
        std::ifstream in(testConfig,std::ios::binary);std::string encrypted((std::istreambuf_iterator<char>(in)),{});
        check(encrypted.find(config.token)==std::string::npos,"does not store the token as plaintext");
    }
    auto request=[&](std::string raw,bool expectContinue=false) {
        const unsigned port=config.port;
        auto future=std::async(std::launch::async,[raw=std::move(raw),port,expectContinue]() {
            SOCKET client=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);ApiResponse response{0,{}};
            DWORD timeout=2000;setsockopt(client,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
            setsockopt(client,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
            sockaddr_in target{};target.sin_family=AF_INET;target.sin_addr.s_addr=htonl(INADDR_LOOPBACK);target.sin_port=htons(static_cast<u_short>(port));
            if(connect(client,reinterpret_cast<sockaddr*>(&target),sizeof(target))==SOCKET_ERROR){closesocket(client);return response;}
            size_t sent=0;const size_t firstSize=expectContinue?raw.find("\r\n\r\n")+4:raw.size();
            while(sent<firstSize){int count=send(client,raw.data()+sent,static_cast<int>(firstSize-sent),0);if(count<=0)break;sent+=count;}
            if(expectContinue) {
                char interim[64]{};const int count=recv(client,interim,sizeof(interim),0);
                if(count<=0||std::string(interim,count).find("100 Continue")==std::string::npos){closesocket(client);return response;}
                while(sent<raw.size()){int size=send(client,raw.data()+sent,static_cast<int>(raw.size()-sent),0);if(size<=0)break;sent+=size;}
            }
            shutdown(client,SD_SEND);
            std::string bytes;char buffer[4096];int count=0;
            while((count=recv(client,buffer,sizeof(buffer),0))>0)bytes.append(buffer,count);
            closesocket(client);
            if(bytes.size()>12)std::from_chars(bytes.data()+9,bytes.data()+12,response.status);
            auto at=bytes.find("\r\n\r\n");if(at!=std::string::npos)response.body=bytes.substr(at+4);
            return response;
        });
        const ULONGLONG deadline=GetTickCount64()+5000;
        while(future.wait_for(std::chrono::milliseconds(5))!=std::future_status::ready&&GetTickCount64()<deadline) {
            MSG message{};while(PeekMessageW(&message,apiWindow,WM_APP,WM_APP,PM_REMOVE))DispatchMessageW(&message);
        }
        return future.get();
    };
    auto http=[&](const std::string& method,const std::string& path,const std::string& body="",const std::string& token="") {
        return method+" "+path+" HTTP/1.1\r\nHost: 127.0.0.1:"+std::to_string(config.port)+
            "\r\nAuthorization: Bearer "+(token.empty()?config.token:token)+
            "\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: "+std::to_string(body.size())+"\r\n\r\n"+body;
    };
    check(request(http("GET","/v1/health")).status==200,"authenticated health request crosses to the UI thread");
    check(request(http("GET","/v1/health","","wrong")).status==401,"rejects a wrong token");
    check(request("GET /v1/health HTTP/1.1\r\nHost: attacker.example\r\nAuthorization: Bearer "+config.token+"\r\n\r\n").status==403,"rejects foreign Host headers");
    check(request("GET /v1/health HTTP/1.1\r\nHost: 127.0.0.1:"+std::to_string(config.port)+
        "\r\nAuthorization: Bearer "+config.token+"\r\nOrigin: https://example.com\r\n\r\n").status==403,"rejects browser-origin requests");
    check(request("POST /v1/todos HTTP/1.1\r\nHost: 127.0.0.1:"+std::to_string(config.port)+
        "\r\nAuthorization: Bearer "+config.token+"\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx").status==400,"rejects ambiguous content lengths");
    check(request("POST /v1/todos HTTP/1.1\r\nHost: 127.0.0.1:"+std::to_string(config.port)+
        "\r\nAuthorization: Bearer "+config.token+"\r\nContent-Length: 20000\r\n\r\n").status==413,"limits request size");
    const std::string title=api::Quote(L"API 中文测试 \"提醒\"\n\U0001f680");
    const std::string create="{\"title\":"+title+",\"remind_at\":"+api::Quote(api::Iso(api::Now()+3600ULL*10000000))+",\"request_id\":\"regression-task\"}";
    const auto before=request(http("GET","/v1/todos"));
    check(request(http("POST","/v1/todos",create,"wrong")).status==401&&request(http("GET","/v1/todos")).body==before.body,"unauthorized writes do not change tasks");
    const auto created=request(http("POST","/v1/todos",create));
    check(created.status==201&&created.body.find(title)!=std::string::npos,"creates and returns a persisted Unicode reminder");
    check(request(http("POST","/v1/todos",create)).status==200,"retries the same request without duplicates");
    auto continued=http("POST","/v1/todos",create);continued.insert(continued.find("\r\n")+2,"Expect: 100-continue\r\n");
    check(request(continued,true).status==200,"supports the Windows PowerShell 100-continue handshake");
    check(request(http("POST","/v1/todos","{\"title\":\"invalid\",\"remind_at\":\"2030-02-30T00:00:00Z\"}")).status==400&&
        request(http("POST","/v1/todos","{\"title\":\"x\",\"title\":\"y\"}")).status==400,"rejects invalid input without creating tasks");
    const std::string path="/v1/todos/api-regression-task";
    check(request(http("GET",path)).status==200,"queries a stable task ID");
    check(request(http("PATCH",path,"{\"completed\":true}")).status==200&&
        request(http("GET",path)).body.find("\"completed\":true")!=std::string::npos,"marks a reminder complete");
    check(request(http("PATCH",path,"{\"title\":\"updated\"}")).status==200&&
        request(http("POST","/v1/todos",create)).status==409,"updates tasks and detects conflicting retry IDs");
    check(request(http("DELETE",path)).status==200&&request(http("GET",path)).status==404&&
        request(http("GET","/v1/todos")).body==before.body,"deletes only the requested task");
    std::wstring wideToken;api::Wide(config.token,wideToken);
    check(Instructions().find(Address())!=std::wstring::npos&&Instructions().find(wideToken)!=std::wstring::npos&&
        Instructions().find(L"request_id")!=std::wstring::npos,"AI handoff includes the actual endpoint, token and retry rules");
    Stop();check(LoadConfig()&&config.enabled&&config.token==originalToken,"restores encrypted configuration across restarts");
    check(GenerateToken(config.token)&&config.token!=originalToken&&SaveConfig()&&Start(),"rotates and persists the access token");
    check(request(http("GET","/v1/health","",originalToken)).status==401,"revokes the previous token after rotation");
    ShutdownLocalApi();
    check(listener==INVALID_SOCKET&&!worker.joinable()&&calls.empty(),"stops the listener, thread and queued work");
    WSACleanup();std::filesystem::remove(testConfig,ec);testConfig.clear();config=Config{};lastError.clear();return ok;
}
#endif
}

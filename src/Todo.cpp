#include "Todo.h"
#include "BoxModel.h"
#include <commctrl.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <cstdint>

namespace nestlone {
namespace {
struct Task {
    std::wstring text;
    uint64_t due=0;
    bool completed=false, acknowledged=false;
};
std::vector<Task> tasks;
HWND scheduler=nullptr,page=nullptr,popup=nullptr;
HFONT uiFont=nullptr;
int editing=-1, reminding=-1;
bool refreshing=false;
#ifdef DESKBOX_TESTING
std::filesystem::path testStore;
#endif
constexpr int List=101,Text=102,Date=103,Time=104,Save=105,New=106,Done=107,Remove=108;
constexpr wchar_t SchedulerClass[]=L"nestlone-D.TodoScheduler";
constexpr wchar_t PageClass[]=L"nestlone-D.TodoPage";
constexpr wchar_t PopupClass[]=L"nestlone-D.TodoReminder";
uint64_t Now() {
    FILETIME ft{};GetSystemTimeAsFileTime(&ft);
    return (uint64_t(ft.dwHighDateTime)<<32)|ft.dwLowDateTime;
}
bool IsDue(const Task& task,uint64_t now) {
    return !task.completed&&!task.acknowledged&&task.due&&task.due<=now;
}
std::filesystem::path StorePath() {
#ifdef DESKBOX_TESTING
    if(!testStore.empty())return testStore;
#endif
    return std::filesystem::path(LayoutPath()).parent_path()/L"todos.dat";
}
bool Store() {
    const auto path=StorePath();const auto temp=path.wstring()+L".tmp";
    std::ofstream out(temp,std::ios::binary|std::ios::trunc);
    const uint32_t magic=0x314f4454,count=static_cast<uint32_t>(tasks.size());
    out.write(reinterpret_cast<const char*>(&magic),4);
    out.write(reinterpret_cast<const char*>(&count),4);
    for(const auto& task:tasks) {
        const uint32_t length=static_cast<uint32_t>(task.text.size());
        const uint8_t flags=(task.completed?1:0)|(task.acknowledged?2:0);
        out.write(reinterpret_cast<const char*>(&task.due),8);
        out.write(reinterpret_cast<const char*>(&flags),1);
        out.write(reinterpret_cast<const char*>(&length),4);
        out.write(reinterpret_cast<const char*>(task.text.data()),length*sizeof(wchar_t));
    }
    out.flush();const bool good=out.good();out.close();
    return good&&MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
}
bool Load() {
    std::ifstream in(StorePath(),std::ios::binary);
    if(!in)return GetFileAttributesW(StorePath().c_str())==INVALID_FILE_ATTRIBUTES;
    uint32_t magic=0,count=0;
    in.read(reinterpret_cast<char*>(&magic),4);in.read(reinterpret_cast<char*>(&count),4);
    if(!in||magic!=0x314f4454||count>10000)return false;
    std::vector<Task> loaded;
    for(uint32_t i=0;i<count;++i) {
        Task task;uint8_t flags=0;uint32_t length=0;
        in.read(reinterpret_cast<char*>(&task.due),8);
        in.read(reinterpret_cast<char*>(&flags),1);in.read(reinterpret_cast<char*>(&length),4);
        if(!in||!length||length>1000||flags>3)return false;
        task.text.resize(length);
        in.read(reinterpret_cast<char*>(task.text.data()),length*sizeof(wchar_t));
        if(!in)return false;
        task.completed=(flags&1)!=0;task.acknowledged=(flags&2)!=0;
        loaded.push_back(std::move(task));
    }
    tasks=std::move(loaded);return true;
}
void Error(HWND owner) {
    MessageBoxW(owner,L"待办保存失败，请检查数据目录是否可写。此次修改未保存。",L"待办",MB_OK|MB_ICONERROR);
}
std::wstring DueLabel(uint64_t due) {
    FILETIME utc{static_cast<DWORD>(due),static_cast<DWORD>(due>>32)},local{};
    SYSTEMTIME st{};FileTimeToLocalFileTime(&utc,&local);FileTimeToSystemTime(&local,&st);
    wchar_t text[64]{};
    swprintf_s(text,L"%04u-%02u-%02u %02u:%02u",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute);
    return text;
}
void Refresh() {
    if(!page)return;
    refreshing=true;
    HWND list=GetDlgItem(page,List);SendMessageW(list,WM_SETREDRAW,FALSE,0);
    ListView_DeleteAllItems(list);
    for(size_t i=0;i<tasks.size();++i) {
        const auto& task=tasks[i];LVITEMW item{};item.mask=LVIF_TEXT;item.iItem=static_cast<int>(i);
        item.pszText=const_cast<wchar_t*>(task.text.c_str());ListView_InsertItem(list,&item);
        auto due=DueLabel(task.due);
        ListView_SetItemText(list,item.iItem,1,due.data());
        const wchar_t* state=task.completed?L"已完成":task.acknowledged?L"已提醒":task.due<=Now()?L"已到期":L"待提醒";
        ListView_SetItemText(list,item.iItem,2,const_cast<wchar_t*>(state));
    }
    if(editing>=0)ListView_SetItemState(list,editing,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
    SendMessageW(list,WM_SETREDRAW,TRUE,0);InvalidateRect(list,nullptr,TRUE);
    refreshing=false;
    EnableWindow(GetDlgItem(page,Done),editing>=0);
    EnableWindow(GetDlgItem(page,Remove),editing>=0);
}
void Editor(int index) {
    editing=index;SYSTEMTIME st{};GetLocalTime(&st);
    if(index<0) {
        refreshing=true;
        ListView_SetItemState(GetDlgItem(page,List),-1,0,LVIS_SELECTED|LVIS_FOCUSED);
        refreshing=false;
    }
    if(index>=0) {
        const auto& task=tasks[index];FILETIME utc{static_cast<DWORD>(task.due),static_cast<DWORD>(task.due>>32)},local{};
        FileTimeToLocalFileTime(&utc,&local);FileTimeToSystemTime(&local,&st);
    } else {
        const uint64_t future=Now()+5ULL*60*10000000;
        FILETIME utc{static_cast<DWORD>(future),static_cast<DWORD>(future>>32)},local{};
        FileTimeToLocalFileTime(&utc,&local);FileTimeToSystemTime(&local,&st);
    }
    SetDlgItemTextW(page,Text,index<0?L"":tasks[index].text.c_str());
    DateTime_SetSystemtime(GetDlgItem(page,Date),GDT_VALID,&st);
    DateTime_SetSystemtime(GetDlgItem(page,Time),GDT_VALID,&st);
    EnableWindow(GetDlgItem(page,Done),index>=0);EnableWindow(GetDlgItem(page,Remove),index>=0);
    SetDlgItemTextW(page,Save,index<0?L"添加待办":L"保存修改");
}
void CheckDue();
bool Dismiss(bool complete) {
    if(reminding<0)return true;
    auto previous=tasks[reminding];tasks[reminding].acknowledged=true;
    if(complete)tasks[reminding].completed=true;
    if(!Store()){tasks[reminding]=std::move(previous);Error(popup);return false;}
    reminding=-1;Refresh();return true;
}
LRESULT CALLBACK ReminderProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg==WM_COMMAND&&(LOWORD(wp)==1||LOWORD(wp)==2)) {
        if(Dismiss(LOWORD(wp)==1))DestroyWindow(hwnd);return 0;
    }
    if(msg==WM_CLOSE){if(Dismiss(false))DestroyWindow(hwnd);return 0;}
    if(msg==WM_DESTROY){popup=nullptr;PostMessageW(scheduler,WM_APP,0,0);return 0;}
    if(msg==WM_CTLCOLORSTATIC){SetBkColor(reinterpret_cast<HDC>(wp),RGB(255,255,255));return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));}
    return DefWindowProcW(hwnd,msg,wp,lp);
}
void CheckDue() {
    if(popup)return;
    const auto now=Now();int next=-1;
    for(size_t i=0;i<tasks.size();++i)
        if(IsDue(tasks[i],now)&&(next<0||tasks[i].due<tasks[next].due))next=static_cast<int>(i);
    if(next<0)return;
    RECT work{}; // Work area follows the monitor containing the cursor.
    POINT cursor{};GetCursorPos(&cursor);MONITORINFO monitor{sizeof(monitor)};
    if(GetMonitorInfoW(MonitorFromPoint(cursor,MONITOR_DEFAULTTOPRIMARY),&monitor))work=monitor.rcWork;
    else SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    const int width=(std::min)(440L,work.right-work.left),height=260;
    popup=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,PopupClass,L"待办提醒 · nestlone-D",
        WS_CAPTION|WS_SYSMENU,work.left+(work.right-work.left-width)/2,work.top+20,width,height,
        scheduler,nullptr,GetModuleHandleW(nullptr),nullptr);
    if(!popup)return;
    reminding=next;
    const UINT dpi=GetDpiForWindow(popup);
    auto scale=[&](int value){return MulDiv(value,static_cast<int>(dpi),96);};
    const int scaledWidth=(std::min)(scale(440),static_cast<int>(work.right-work.left));
    SetWindowPos(popup,nullptr,work.left+(work.right-work.left-scaledWidth)/2,work.top+scale(20),
        scaledWidth,scale(height),SWP_NOZORDER|SWP_NOACTIVATE);
    RECT client{};GetClientRect(popup,&client);
    const int logicalWidth=MulDiv(client.right,96,static_cast<int>(dpi));
    auto add=[&](const wchar_t* cls,const wchar_t* text,DWORD style,int id,int x,int y,int w,int h) {
        HWND control=CreateWindowW(cls,text,WS_CHILD|WS_VISIBLE|style,scale(x),scale(y),scale(w),scale(h),popup,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),nullptr,nullptr);
        SendMessageW(control,WM_SETFONT,reinterpret_cast<WPARAM>(uiFont),TRUE);
    };
    add(L"STATIC",DueLabel(tasks[next].due).c_str(),0,0,20,14,logicalWidth-40,24);
    add(L"EDIT",tasks[next].text.c_str(),ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL|WS_VSCROLL,0,20,45,logicalWidth-40,100);
    add(L"BUTTON",L"完成",BS_PUSHBUTTON,1,20,165,100,32);
    add(L"BUTTON",L"关闭提醒",BS_PUSHBUTTON,2,logicalWidth-135,165,110,32);
    ShowWindow(popup,SW_SHOWNOACTIVATE);
}
LRESULT CALLBACK SchedulerProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg==WM_TIMER||msg==WM_APP||msg==WM_TIMECHANGE){CheckDue();return 0;}
    return DefWindowProcW(hwnd,msg,wp,lp);
}
LRESULT CALLBACK PageProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_SIZE: {
        const int w=LOWORD(lp),h=HIWORD(lp);
        auto place=[&](int id,int x,int y,int width,int height){SetWindowPos(GetDlgItem(hwnd,id),nullptr,x,y,(std::max)(20,width),height,SWP_NOZORDER|SWP_NOACTIVATE);};
        place(Text,0,38,w,64);place(Date,0,114,145,28);place(Time,155,114,100,28);
        place(Save,0,154,100,30);place(New,110,154,90,30);
        place(List,0,200,w,(std::max)(80,h-248));place(Done,0,h-36,110,30);place(Remove,120,h-36,90,30);
        HWND list=GetDlgItem(hwnd,List);ListView_SetColumnWidth(list,0,(std::max)(90,w-230));
        ListView_SetColumnWidth(list,1,148);ListView_SetColumnWidth(list,2,75);return 0;
    }
    case WM_NOTIFY: {
        const auto* header=reinterpret_cast<NMHDR*>(lp);
        if(header->idFrom==List&&header->code==LVN_ITEMCHANGED&&!refreshing) {
            const auto* change=reinterpret_cast<NMLISTVIEW*>(lp);
            if((change->uChanged&LVIF_STATE)&&(change->uNewState&LVIS_SELECTED)&&!(change->uOldState&LVIS_SELECTED))
                Editor(change->iItem);
        }return 0;
    }
    case WM_COMMAND: {
        const int id=LOWORD(wp);
        if(id==New){Editor(-1);SetFocus(GetDlgItem(hwnd,Text));return 0;}
        if(id==Save) {
            wchar_t text[1001]{};GetDlgItemTextW(hwnd,Text,text,1001);
            std::wstring value=text;const auto first=value.find_first_not_of(L" \t\r\n");
            if(first==std::wstring::npos){MessageBoxW(hwnd,L"请输入待办内容。",L"待办",MB_OK);return 0;}
            SYSTEMTIME date{},time{};
            DateTime_GetSystemtime(GetDlgItem(hwnd,Date),&date);DateTime_GetSystemtime(GetDlgItem(hwnd,Time),&time);
            date.wHour=time.wHour;date.wMinute=time.wMinute;date.wSecond=0;date.wMilliseconds=0;
            SYSTEMTIME utc{};FILETIME ft{};
            if(!TzSpecificLocalTimeToSystemTime(nullptr,&date,&utc)||!SystemTimeToFileTime(&utc,&ft))return 0;
            const uint64_t due=(uint64_t(ft.dwHighDateTime)<<32)|ft.dwLowDateTime;
            if(due<=Now()){MessageBoxW(hwnd,L"请选择将来的提醒时间。",L"待办",MB_OK);return 0;}
            if(editing==reminding&&popup){MessageBoxW(hwnd,L"请先关闭这条待办的提醒弹窗。",L"待办",MB_OK);return 0;}
            if(editing<0&&tasks.size()>=10000)return 0;
            auto previous=tasks;
            Task task{value.substr(first),due,false,false};
            if(editing<0)tasks.push_back(std::move(task));else tasks[editing]=std::move(task);
            if(!Store()){tasks=std::move(previous);Error(hwnd);return 0;}
            Editor(-1);Refresh();CheckDue();return 0;
        }
        if((id==Done||id==Remove)&&editing>=0) {
            if(popup){MessageBoxW(hwnd,L"请先处理当前提醒弹窗。",L"待办",MB_OK);return 0;}
            if(id==Remove&&MessageBoxW(hwnd,L"删除这条待办？",L"待办",MB_YESNO|MB_ICONQUESTION)!=IDYES)return 0;
            auto previous=tasks;
            if(id==Remove)tasks.erase(tasks.begin()+editing);
            else {tasks[editing].completed=!tasks[editing].completed;tasks[editing].acknowledged=tasks[editing].completed;}
            if(!Store()){tasks=std::move(previous);Error(hwnd);return 0;}
            Editor(-1);Refresh();CheckDue();return 0;
        }return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wp),RGB(26,26,26));SetBkColor(reinterpret_cast<HDC>(wp),RGB(255,255,255));
        return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
    case WM_DESTROY:page=nullptr;editing=-1;return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
void Register(const wchar_t* name,WNDPROC proc) {
    WNDCLASSW wc{};wc.hInstance=GetModuleHandleW(nullptr);wc.lpfnWndProc=proc;wc.lpszClassName=name;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hbrBackground=static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    RegisterClassW(&wc);
}
}
void InitializeTodos(HWND owner) {
    if(scheduler)return;
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_DATE_CLASSES|ICC_LISTVIEW_CLASSES};InitCommonControlsEx(&controls);
    Register(SchedulerClass,SchedulerProc);Register(PageClass,PageProc);Register(PopupClass,ReminderProc);
    uiFont=CreateFontW(-16,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    if(!Load()) {
        MessageBoxW(owner,L"待办数据无法读取。为保护原始数据，本次不启用待办功能。",L"待办",MB_OK|MB_ICONWARNING);
        return;
    }
    scheduler=CreateWindowExW(0,SchedulerClass,L"",WS_POPUP,0,0,0,0,owner,nullptr,GetModuleHandleW(nullptr),nullptr);
    if(scheduler){SetTimer(scheduler,1,1000,nullptr);PostMessageW(scheduler,WM_APP,0,0);}
}
void ShutdownTodos() {
    // Do not acknowledge on application exit: unfinished reminders reappear next launch.
    if(popup)DestroyWindow(popup);
    if(scheduler){KillTimer(scheduler,1);DestroyWindow(scheduler);scheduler=nullptr;}
    if(uiFont){DeleteObject(uiFont);uiFont=nullptr;}
    reminding=-1;
}
HWND CreateTodoPage(HWND parent,HFONT font) {
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_DATE_CLASSES|ICC_LISTVIEW_CLASSES};InitCommonControlsEx(&controls);
    Register(PageClass,PageProc);
    page=CreateWindowExW(WS_EX_CONTROLPARENT,PageClass,L"",WS_CHILD|WS_CLIPCHILDREN,178,28,330,480,parent,nullptr,GetModuleHandleW(nullptr),nullptr);
    auto add=[&](const wchar_t* cls,const wchar_t* text,DWORD style,int id,int x,int y,int w,int h) {
        HWND control=CreateWindowW(cls,text,WS_CHILD|WS_VISIBLE|style,x,y,w,h,page,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),nullptr,nullptr);
        SendMessageW(control,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);return control;
    };
    add(L"STATIC",L"待办",0,0,0,0,180,28);
    HWND input=add(L"EDIT",L"",WS_TABSTOP|WS_BORDER|ES_MULTILINE|ES_WANTRETURN|ES_AUTOVSCROLL|WS_VSCROLL,Text,0,38,330,64);
    SendMessageW(input,EM_SETLIMITTEXT,1000,0);
    HWND date=add(DATETIMEPICK_CLASSW,L"",WS_TABSTOP|DTS_SHORTDATEFORMAT,Date,0,114,145,28);
    DateTime_SetFormat(date,L"yyyy-MM-dd");
    HWND time=add(DATETIMEPICK_CLASSW,L"",WS_TABSTOP|DTS_TIMEFORMAT,Time,155,114,100,28);
    DateTime_SetFormat(time,L"HH:mm");
    add(L"BUTTON",L"添加待办",WS_TABSTOP,Save,0,154,100,30);add(L"BUTTON",L"清空输入",WS_TABSTOP,New,110,154,90,30);
    HWND list=add(WC_LISTVIEWW,L"",WS_TABSTOP|WS_BORDER|LVS_REPORT|LVS_SINGLESEL|LVS_SHOWSELALWAYS,List,0,200,330,230);
    ListView_SetExtendedListViewStyle(list,LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER|LVS_EX_LABELTIP);
    const wchar_t* columns[]={L"内容",L"提醒时间",L"状态"};
    for(int i=0;i<3;++i){LVCOLUMNW col{};col.mask=LVCF_TEXT|LVCF_WIDTH;col.pszText=const_cast<wchar_t*>(columns[i]);col.cx=100;ListView_InsertColumn(list,i,&col);}
    add(L"BUTTON",L"切换完成状态",WS_TABSTOP,Done,0,444,110,30);add(L"BUTTON",L"删除",WS_TABSTOP,Remove,120,444,90,30);
    if(!scheduler) {EnableWindow(page,FALSE);SetWindowTextW(GetDlgItem(page,Save),L"待办不可用");}
    Editor(-1);Refresh();return page;
}
#ifdef DESKBOX_TESTING
bool RunTodoRegressionChecks() {
    if(scheduler||page||popup)return false;
    const auto original=tasks;
    testStore=std::filesystem::absolute(L"build/todo-regression.dat");
    const uint64_t now=Now();
    Task due{L"测试 \"待办\"\n第二行",now-10000000,false,false};
    bool ok=IsDue(due,now);
    auto future=due;future.due=now+10000000;ok=ok&&!IsDue(future,now);
    auto complete=due;complete.completed=true;ok=ok&&!IsDue(complete,now);
    auto acknowledged=due;acknowledged.acknowledged=true;ok=ok&&!IsDue(acknowledged,now);
    tasks={due,complete,acknowledged,due};ok=Store()&&ok;
    tasks.clear();ok=Load()&&ok;
    ok=ok&&tasks.size()==4&&tasks[0].text==due.text&&tasks[0].due==due.due&&
        tasks[1].completed&&tasks[2].acknowledged;
    InitializeTodos(nullptr);
    CheckDue();const HWND first=popup;
    ok=ok&&first&&reminding==0;
    CheckDue();ok=ok&&popup==first&&!tasks[0].acknowledged;
    ShutdownTodos();
    ok=ok&&!tasks[0].acknowledged; // Exiting does not silently dismiss a reminder.
    InitializeTodos(nullptr);CheckDue();ok=ok&&popup&&reminding==0;
    if(popup)SendMessageW(popup,WM_CLOSE,0,0);
    ok=ok&&tasks[0].acknowledged&&!tasks[0].completed&&!popup;
    CheckDue();ok=ok&&popup&&reminding==3;
    if(popup)SendMessageW(popup,WM_COMMAND,1,0);
    ok=ok&&tasks[3].completed&&tasks[3].acknowledged&&!popup;
    ShutdownTodos();tasks.clear();ok=Load()&&ok;
    ok=ok&&tasks.size()==4&&tasks[0].acknowledged&&!IsDue(tasks[0],Now());
    InitializeTodos(nullptr);
    CreateTodoPage(scheduler,uiFont);
    ListView_SetItemState(GetDlgItem(page,List),0,LVIS_SELECTED,LVIS_SELECTED);
    ok=ok&&editing==0;
    Editor(-1);
    ok=ok&&editing==-1&&ListView_GetNextItem(GetDlgItem(page,List),-1,LVNI_SELECTED)==-1;
    ListView_SetItemState(GetDlgItem(page,List),0,LVIS_SELECTED,LVIS_SELECTED);
    ok=ok&&editing==0;
    DestroyWindow(page);ShutdownTodos();
    // Truncated data must not replace a valid in-memory collection.
    {std::ofstream corrupt(testStore,std::ios::binary|std::ios::trunc);corrupt.put('x');}
    ok=!Load()&&tasks.size()==4&&ok;
    std::error_code error;std::filesystem::remove(testStore,error);
    testStore.clear();tasks=original;return ok;
}
#endif
}

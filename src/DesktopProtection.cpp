#include "DesktopProtection.h"
#include "log.h"
#include <objbase.h>
#include <commctrl.h>
#include <string>
#include <cstdio>
#include <new>

namespace nestlone {
namespace {
constexpr wchar_t lease[]=L"nestlone-D.HiddenListViewOwner";
struct Shared {
    DWORD version=1,owner=0,listProcess=0;
    volatile LONG status=0; // 0 disarmed, 1 armed, 2 recovering, 3 recovery completed
    volatile LONG tripped=0,shutdown=0;
    volatile LONG operation=0;
    alignas(8) volatile LONG64 heartbeat=0;
    HWND list=nullptr,surface=nullptr;
};
HANDLE mapping=nullptr,helper=nullptr,stopEvent=nullptr;
Shared* shared=nullptr;
ULONGLONG ActiveTime() {ULONGLONG now=0;QueryUnbiasedInterruptTime(&now);return now/10000;}
LONG Read(volatile LONG& value){return InterlockedCompareExchange(&value,0,0);}
bool RestoreOwned(const Shared& data) {
    DWORD process=0;GetWindowThreadProcessId(data.list,&process);
    if(!IsWindow(data.list)||process!=data.listProcess||
        reinterpret_cast<ULONG_PTR>(GetPropW(data.list,lease))!=data.owner)return false;
    wchar_t name[32]{};GetClassNameW(data.list,name,32);
    if(wcscmp(name,WC_LISTVIEWW)!=0)return false;
    // Do not wait for either process's UI thread when attempting recovery.
    const bool queued=ShowWindowAsync(data.list,SW_SHOWNOACTIVATE)!=FALSE;
    if(queued&&reinterpret_cast<ULONG_PTR>(GetPropW(data.list,lease))==data.owner)RemovePropW(data.list,lease);
    DWORD owner=0;GetWindowThreadProcessId(data.surface,&owner);
    if(owner==data.owner)ShowWindowAsync(data.surface,SW_HIDE);
    return queued;
}
void CloseProtectionHandles() {
    if(shared){UnmapViewOfFile(shared);shared=nullptr;}
    if(mapping){CloseHandle(mapping);mapping=nullptr;}
    if(helper){CloseHandle(helper);helper=nullptr;}
    if(stopEvent){CloseHandle(stopEvent);stopEvent=nullptr;}
}
bool Launch() {
    if(helper&&WaitForSingleObject(helper,0)==WAIT_TIMEOUT)return true;
    CloseProtectionHandles();
    GUID guid{};if(FAILED(CoCreateGuid(&guid)))return false;
    wchar_t unique[40]{};StringFromGUID2(guid,unique,40);
    const std::wstring name=L"Local\\nestlone-desktop-guard-"+std::wstring(unique);
    mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Shared),name.c_str());
    if(!mapping)return false;
    shared=static_cast<Shared*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(Shared)));
    if(!shared){CloseProtectionHandles();return false;}
    new(shared) Shared;shared->owner=GetCurrentProcessId();
    const std::wstring eventName=name+L".ready";
    HANDLE ready=CreateEventW(nullptr,TRUE,FALSE,eventName.c_str());
    stopEvent=CreateEventW(nullptr,TRUE,FALSE,(name+L".stop").c_str());
    wchar_t exe[32768]{};const DWORD length=GetModuleFileNameW(nullptr,exe,32768);
    if(!ready||!stopEvent||!length||length>=32768){if(ready)CloseHandle(ready);CloseProtectionHandles();return false;}
    std::wstring command=L"\""+std::wstring(exe)+L"\" --desktop-guard "+std::to_wstring(GetCurrentProcessId())+L" "+name;
    STARTUPINFOW startup{};startup.cb=sizeof(startup);startup.dwFlags=STARTF_USESHOWWINDOW;startup.wShowWindow=SW_HIDE;
    PROCESS_INFORMATION child{};
    if(!CreateProcessW(exe,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)) {
        CloseHandle(ready);CloseProtectionHandles();return false;
    }
    CloseHandle(child.hThread);helper=child.hProcess;
    HANDLE events[]={ready,helper};
    const DWORD result=WaitForMultipleObjects(2,events,FALSE,2000);CloseHandle(ready);
    if(result!=WAIT_OBJECT_0) {
        DWORD exitCode=0;GetExitCodeProcess(helper,&exitCode);
        db::LogF("[protection] helper startup failed wait=%lu exit=%lu",result,exitCode);
        InterlockedExchange(&shared->shutdown,1);SetEvent(stopEvent);CloseProtectionHandles();SetLastError(result==WAIT_TIMEOUT?ERROR_TIMEOUT:ERROR_PROCESS_ABORTED);return false;
    }
    db::LogF("[protection] independent recovery helper ready pid=%lu",child.dwProcessId);
    return true;
}
}
bool ProtectDesktop(HWND listview,HWND surface) {
    if(!IsWindow(listview)||!IsWindow(surface)||!Launch())return false;
    if(Read(shared->status)==2)return false;
    // Disarm before changing the watched generation; an old HWND must never
    // cause a different Explorer window or a newer instance to be touched.
    InterlockedExchange(&shared->status,0);
    shared->list=listview;shared->surface=surface;GetWindowThreadProcessId(listview,&shared->listProcess);
    DesktopProtectionHeartbeat();InterlockedExchange(&shared->tripped,0);
    InterlockedExchange(&shared->status,1);return true;
}
void DesktopProtectionHeartbeat() {
    if(shared)InterlockedExchange64(&shared->heartbeat,static_cast<LONG64>(ActiveTime()));
}
bool DesktopProtectionFailed() {
    return shared&&(Read(shared->tripped)!=0||Read(shared->status)==2||
        (helper&&WaitForSingleObject(helper,0)==WAIT_OBJECT_0));
}
void DisarmDesktopProtection() {
    if(shared)InterlockedCompareExchange(&shared->status,0,1);
}
void ShutdownDesktopProtection() {
    if(shared){DisarmDesktopProtection();InterlockedExchange(&shared->shutdown,1);}
    if(stopEvent)SetEvent(stopEvent);
    // Native icons are already restored. Bound the wait even if the helper
    // itself failed; normal helpers exit immediately, releasing the EXE image.
    if(helper)WaitForSingleObject(helper,500);
    CloseProtectionHandles();
}
DesktopOperationScope::DesktopOperationScope(DesktopOperation operation) {
    if(shared)previous=InterlockedExchange(&shared->operation,static_cast<LONG>(operation));
}
DesktopOperationScope::~DesktopOperationScope() {
    if(shared)InterlockedExchange(&shared->operation,previous);
}
int DesktopGuard(const wchar_t* arguments) {
    DWORD owner=0;wchar_t name[160]{};
    if(swscanf_s(arguments,L"--desktop-guard %lu %159ls",&owner,name,160)!=2)return 2;
    HANDLE source=OpenProcess(SYNCHRONIZE,FALSE,owner);
    HANDLE map=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name);
    if(!source||!map){if(source)CloseHandle(source);if(map)CloseHandle(map);return 3;}
    auto* data=static_cast<Shared*>(MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(Shared)));
    if(!data||data->version!=1||data->owner!=owner){if(data)UnmapViewOfFile(data);CloseHandle(source);CloseHandle(map);return 4;}
    HANDLE ready=OpenEventW(EVENT_MODIFY_STATE,FALSE,(std::wstring(name)+L".ready").c_str());
    HANDLE stop=OpenEventW(SYNCHRONIZE,FALSE,(std::wstring(name)+L".stop").c_str());
    if(!stop){if(ready)CloseHandle(ready);UnmapViewOfFile(data);CloseHandle(map);CloseHandle(source);return 5;}
    if(ready){SetEvent(ready);CloseHandle(ready);}
    for(;;) {
        HANDLE waits[]={source,stop};
        const DWORD exited=WaitForMultipleObjects(2,waits,FALSE,1000);
        if(exited==WAIT_OBJECT_0){RestoreOwned(*data);break;}
        if(exited==WAIT_OBJECT_0+1||exited==WAIT_FAILED||Read(data->shutdown))break;
        if(Read(data->status)!=1)continue;
        const ULONGLONG last=static_cast<ULONGLONG>(InterlockedCompareExchange64(&data->heartbeat,0,0));
        if(ActiveTime()-last<15000)continue;
        DWORD_PTR response=0;
        if(SendMessageTimeoutW(data->surface,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,200,&response))continue;
        if(InterlockedCompareExchange(&data->status,2,1)!=1)continue;
        const auto fresh=static_cast<ULONGLONG>(InterlockedCompareExchange64(&data->heartbeat,0,0));
        if(ActiveTime()-fresh<15000){InterlockedExchange(&data->status,1);continue;}
        InterlockedExchange(&data->tripped,1);
        const bool recovered=RestoreOwned(*data);
#ifndef DESKBOX_TESTING
        const LONG operation=Read(data->operation);
        db::LogInit();db::LogF("[protection] UI heartbeat stalled; operation=%ld native-recovery-queued=%d owner=%lu",operation,recovered,owner);db::LogClose();
#else
        (void)recovered;
#endif
        InterlockedExchange(&data->status,3);
    }
    UnmapViewOfFile(data);CloseHandle(map);CloseHandle(source);CloseHandle(stop);return 0;
}
#ifdef DESKBOX_TESTING
int DesktopProtectionTestOwner(const wchar_t* arguments) {
    unsigned long long raw=0;wchar_t name[160]{};unsigned mode=0;
    if(swscanf_s(arguments,L"--guard-test-owner %llu %159ls %u",&raw,name,160,&mode)!=3)return 2;
    HWND list=reinterpret_cast<HWND>(static_cast<ULONG_PTR>(raw));
    HWND surface=CreateWindowExW(0,L"STATIC",L"",WS_POPUP,-30000,-30000,8,8,nullptr,nullptr,nullptr,nullptr);
    HANDLE ready=OpenEventW(EVENT_MODIFY_STATE,FALSE,(std::wstring(name)+L".ready").c_str());
    HANDLE quit=OpenEventW(SYNCHRONIZE,FALSE,(std::wstring(name)+L".quit").c_str());
    HANDLE hang=OpenEventW(SYNCHRONIZE,FALSE,(std::wstring(name)+L".hang").c_str());
    if(!surface)return 31;if(!ready)return 32;if(!quit)return 33;
    if(!ProtectDesktop(list,surface))return static_cast<int>(100+GetLastError());
    SetPropW(list,lease,reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(GetCurrentProcessId())));
    ShowWindowAsync(list,SW_HIDE);
    SetEvent(ready);
    if(mode&&hang){
        if(WaitForSingleObject(hang,10000)!=WAIT_OBJECT_0)ExitProcess(34);
        InterlockedExchange64(&shared->heartbeat,static_cast<LONG64>(ActiveTime())-16000);
    }
    // Deliberately do not pump this sacrificial process's UI. ExitProcess
    // bypasses normal cleanup, just like forced application termination.
    WaitForSingleObject(quit,10000);ExitProcess(0);
}
bool RunDesktopProtectionChecks() {
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_LISTVIEW_CLASSES};InitCommonControlsEx(&controls);
    bool ok=true;
    for(unsigned mode:{0u,1u}) {
        HWND frame=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,L"STATIC",L"",WS_POPUP|WS_VISIBLE,-30000,-30000,16,16,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        HWND list=CreateWindowExW(0,WC_LISTVIEWW,L"",WS_CHILD|WS_VISIBLE,0,0,8,8,frame,nullptr,GetModuleHandleW(nullptr),nullptr);
        GUID guid{};CoCreateGuid(&guid);wchar_t unique[40]{};StringFromGUID2(guid,unique,40);
        const std::wstring name=L"Local\\nestlone-guard-test-"+std::wstring(unique);
        HANDLE ready=CreateEventW(nullptr,TRUE,FALSE,(name+L".ready").c_str());
        HANDLE quit=CreateEventW(nullptr,TRUE,FALSE,(name+L".quit").c_str());
        HANDLE hang=CreateEventW(nullptr,TRUE,FALSE,(name+L".hang").c_str());
        wchar_t exe[32768]{};GetModuleFileNameW(nullptr,exe,32768);
        std::wstring command=L"\""+std::wstring(exe)+L"\" --guard-test-owner "+
            std::to_wstring(reinterpret_cast<ULONG_PTR>(list))+L" "+name+L" "+std::to_wstring(mode);
        STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION child{};
        bool started=CreateProcessW(exe,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)!=FALSE;
        auto pumpUntil=[&](auto predicate) {
            const auto until=GetTickCount64()+6000;
            while(!predicate()&&GetTickCount64()<until) {
                MSG message{};
                for(int count=0;count<32&&PeekMessageW(&message,nullptr,0,0,PM_REMOVE);++count){
                    TranslateMessage(&message);DispatchMessageW(&message);
                    if(predicate())return true;
                }
                MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);
            }
            return predicate();
        };
        bool hidden=started&&pumpUntil([&]{return WaitForSingleObject(ready,0)==WAIT_OBJECT_0&&!IsWindowVisible(list);});
        if(!mode)SetEvent(quit);
        else SetEvent(hang);
        const bool restored=hidden&&pumpUntil([&]{return IsWindowVisible(list)&&!GetPropW(list,lease);});
        const bool stillAlive=started&&WaitForSingleObject(child.hProcess,0)==WAIT_TIMEOUT;
        const bool passed=restored&&(!mode||stillAlive);
        if(!passed){DWORD exitCode=0;if(started)GetExitCodeProcess(child.hProcess,&exitCode);
            printf("recovery diagnostics: started=%d hidden=%d restored=%d owner-alive=%d exit=%lu ready=%lu\n",started,hidden,restored,stillAlive,exitCode,WaitForSingleObject(ready,0));}
        printf("%s recovery %s on an isolated test ListView\n",passed?"PASS":"FAIL",mode?"unresponsive-owner failover without termination":"forced-owner-exit recovery");
        ok=passed&&ok;SetEvent(quit);
        if(started){pumpUntil([&]{return WaitForSingleObject(child.hProcess,0)==WAIT_OBJECT_0;});CloseHandle(child.hThread);CloseHandle(child.hProcess);}
        CloseHandle(ready);CloseHandle(quit);CloseHandle(hang);DestroyWindow(list);DestroyWindow(frame);
    }
    return ok;
}
#endif
}

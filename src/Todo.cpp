#include "Todo.h"
#include "BoxModel.h"
#include "LocalApi.h"
#include "ApiJson.h"
#include <commctrl.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <cstdint>
#include <unordered_set>

namespace nestlone {
namespace {
std::wstring NewTaskId() {
    GUID guid{};if(FAILED(CoCreateGuid(&guid)))return {};
    wchar_t value[40]{};StringFromGUID2(guid,value,40);return std::wstring(value+1,36);
}
struct Task {
    std::wstring text;
    uint64_t due=0;
    bool completed=false, acknowledged=false;
    std::wstring id=NewTaskId();
};
std::vector<Task> tasks;
HWND scheduler=nullptr,page=nullptr,popup=nullptr;
HFONT uiFont=nullptr;
int editing=-1, reminding=-1;
bool refreshing=false;
struct ReminderView {
    HFONT label=nullptr,body=nullptr,smallFont=nullptr;
    RECT content{},work{};
    int width=440,height=220,textHeight=0,scroll=0,queued=0;
    int dragY=-1,dragScroll=0;
    UINT dpi=96;
    ULONGLONG animationStart=0;
    int targetX=0,targetY=0;
} reminder;
int Px(int value) {return MulDiv(value,static_cast<int>(reminder.dpi),96);}
void ReleaseReminderFonts() {
    for(HFONT font:{reminder.label,reminder.body,reminder.smallFont})if(font)DeleteObject(font);
    reminder.label=reminder.body=reminder.smallFont=nullptr;
}
int PendingReminderCount(uint64_t now) {
    int count=0;
    for(size_t i=0;i<tasks.size();++i)
        if(static_cast<int>(i)!=reminding&&!tasks[i].completed&&!tasks[i].acknowledged&&tasks[i].due&&tasks[i].due<=now)++count;
    return count;
}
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
    const uint32_t magic=0x324f4454,count=static_cast<uint32_t>(tasks.size());
    out.write(reinterpret_cast<const char*>(&magic),4);
    out.write(reinterpret_cast<const char*>(&count),4);
    for(const auto& task:tasks) {
        const uint32_t length=static_cast<uint32_t>(task.text.size());
        const uint8_t flags=(task.completed?1:0)|(task.acknowledged?2:0);
        out.write(reinterpret_cast<const char*>(&task.due),8);
        out.write(reinterpret_cast<const char*>(&flags),1);
        out.write(reinterpret_cast<const char*>(&length),4);
        out.write(reinterpret_cast<const char*>(task.text.data()),length*sizeof(wchar_t));
        const uint32_t idLength=static_cast<uint32_t>(task.id.size());
        if(!idLength||idLength>68)return false;
        out.write(reinterpret_cast<const char*>(&idLength),4);
        out.write(reinterpret_cast<const char*>(task.id.data()),idLength*sizeof(wchar_t));
    }
    out.flush();const bool good=out.good();out.close();
    return good&&MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
}
bool Load() {
    std::ifstream in(StorePath(),std::ios::binary);
    if(!in)return GetFileAttributesW(StorePath().c_str())==INVALID_FILE_ATTRIBUTES;
    uint32_t magic=0,count=0;
    in.read(reinterpret_cast<char*>(&magic),4);in.read(reinterpret_cast<char*>(&count),4);
    if(!in||(magic!=0x314f4454&&magic!=0x324f4454)||count>10000)return false;
    std::vector<Task> loaded;
    std::unordered_set<std::wstring> ids;
    for(uint32_t i=0;i<count;++i) {
        Task task;uint8_t flags=0;uint32_t length=0;
        in.read(reinterpret_cast<char*>(&task.due),8);
        in.read(reinterpret_cast<char*>(&flags),1);in.read(reinterpret_cast<char*>(&length),4);
        if(!in||!length||length>1000||flags>3)return false;
        task.text.resize(length);
        in.read(reinterpret_cast<char*>(task.text.data()),length*sizeof(wchar_t));
        if(!in)return false;
        if(magic==0x324f4454) {
            uint32_t lengthId=0;in.read(reinterpret_cast<char*>(&lengthId),4);
            if(!in||!lengthId||lengthId>68)return false;
            task.id.resize(lengthId);in.read(reinterpret_cast<char*>(task.id.data()),lengthId*sizeof(wchar_t));
            if(!in||task.id.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")!=std::wstring::npos)return false;
        }
        if(!ids.insert(task.id).second)return false;
        task.completed=(flags&1)!=0;task.acknowledged=(flags&2)!=0;
        loaded.push_back(std::move(task));
    }
    tasks=std::move(loaded);
    // Atomic upgrade preserves the old file if saving the new stable IDs fails.
    in.close();
    if(magic==0x314f4454) {
        const auto backup=StorePath().wstring()+L".pre-api";
        if(!CopyFileW(StorePath().c_str(),backup.c_str(),TRUE)&&GetLastError()!=ERROR_FILE_EXISTS)return false;
        return Store();
    }
    return true;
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
void Rounded(HDC dc,RECT rect,int radius,COLORREF fill,COLORREF border) {
    Gdiplus::Graphics graphics(dc);graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float x=static_cast<float>(rect.left)+0.5f,y=static_cast<float>(rect.top)+0.5f;
    const float w=static_cast<float>(rect.right-rect.left)-1,h=static_cast<float>(rect.bottom-rect.top)-1;
    const float d=static_cast<float>((std::min)(radius*2,static_cast<int>((std::min)(rect.right-rect.left-1,rect.bottom-rect.top-1))));
    Gdiplus::GraphicsPath path;
    path.AddArc(x,y,d,d,180,90);path.AddArc(x+w-d,y,d,d,270,90);
    path.AddArc(x+w-d,y+h-d,d,d,0,90);path.AddArc(x,y+h-d,d,d,90,90);path.CloseFigure();
    auto color=[](COLORREF value){return Gdiplus::Color(255,GetRValue(value),GetGValue(value),GetBValue(value));};
    Gdiplus::SolidBrush brush(color(fill));graphics.FillPath(&brush,&path);
    Gdiplus::Pen pen(color(border));graphics.DrawPath(&pen,&path);
}
void Label(HDC dc,const std::wstring& text,RECT rect,HFONT font,COLORREF color,UINT flags=DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX) {
    auto old=SelectObject(dc,font);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);
    DrawTextW(dc,text.c_str(),static_cast<int>(text.size()),&rect,flags);SelectObject(dc,old);
}
RECT ScrollTrack() {
    return {reminder.width-Px(14),reminder.content.top,reminder.width-Px(11),reminder.content.bottom};
}
RECT ScrollThumb() {
    RECT thumb=ScrollTrack();const int visible=reminder.content.bottom-reminder.content.top;
    const int thumbHeight=(std::max)(Px(22),MulDiv(visible,visible,(std::max)(1,reminder.textHeight)));
    thumb.top+=MulDiv(reminder.scroll,visible-thumbHeight,(std::max)(1,reminder.textHeight-visible));
    thumb.bottom=thumb.top+thumbHeight;return thumb;
}
void ScrollReminder(int pixels) {
    const int maxScroll=(std::max)(0,reminder.textHeight-static_cast<int>(reminder.content.bottom-reminder.content.top));
    const int updated=std::clamp(reminder.scroll+pixels,0,maxScroll);
    if(updated==reminder.scroll)return;
    reminder.scroll=updated;RECT dirty{Px(20),reminder.content.top,reminder.width-Px(8),reminder.content.bottom};
    InvalidateRect(popup,&dirty,FALSE);
}
void PaintReminder(HDC target) {
    if(reminding<0)return;
    const int w=reminder.width,h=reminder.height;
    HDC dc=CreateCompatibleDC(target);HBITMAP bitmap=CreateCompatibleBitmap(target,w,h);
    if(!dc||!bitmap){if(dc)DeleteDC(dc);if(bitmap)DeleteObject(bitmap);return;}
    auto old=SelectObject(dc,bitmap);
    RECT all{0,0,w,h};FillRect(dc,&all,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    Rounded(dc,all,Px(16),RGB(255,255,255),RGB(222,224,227));
    RECT badge{Px(24),Px(21),Px(48),Px(45)};
    Rounded(dc,badge,Px(8),RGB(245,245,246),RGB(245,245,246));
    {
        Gdiplus::Graphics g(dc);g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Pen pen(Gdiplus::Color(255,65,65,68),1.4f*reminder.dpi/96);
        g.DrawEllipse(&pen,static_cast<float>(Px(30)),static_cast<float>(Px(27)),static_cast<float>(Px(12)),static_cast<float>(Px(12)));
        g.DrawLine(&pen,Px(36),Px(30),Px(36),Px(34));g.DrawLine(&pen,Px(36),Px(34),Px(39),Px(34));
    }
    Label(dc,L"待办提醒",{Px(58),Px(21),Px(150),Px(45)},reminder.label,RGB(90,90,95));
    if(reminder.queued)Label(dc,L"还有 "+std::to_wstring(reminder.queued)+L" 条待处理",
        {Px(152),Px(21),w-Px(64),Px(45)},reminder.smallFont,RGB(125,125,130),DT_RIGHT|DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX);
    const int saved=SaveDC(dc);IntersectClipRect(dc,reminder.content.left,reminder.content.top,reminder.content.right,reminder.content.bottom);
    RECT body=reminder.content;body.top-=reminder.scroll;body.bottom=body.top+reminder.textHeight;
    Label(dc,tasks[reminding].text,body,reminder.body,RGB(27,27,30),DT_WORDBREAK|DT_EDITCONTROL|DT_NOPREFIX);
    RestoreDC(dc,saved);
    if(reminder.textHeight>reminder.content.bottom-reminder.content.top) {
        RECT track=ScrollTrack();SetDCBrushColor(dc,RGB(245,245,246));FillRect(dc,&track,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        RECT thumb=ScrollThumb();SetDCBrushColor(dc,RGB(185,185,190));FillRect(dc,&thumb,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    Label(dc,DueLabel(tasks[reminding].due),{Px(24),reminder.content.bottom+Px(12),w-Px(24),reminder.content.bottom+Px(34)},
        reminder.smallFont,RGB(125,125,130));
    BitBlt(target,0,0,w,h,dc,0,0,SRCCOPY);SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);
}
LRESULT CALLBACK ReminderButtonProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR) {
    if(msg==WM_MOUSEMOVE) {
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,hwnd,0};TrackMouseEvent(&track);
        InvalidateRect(hwnd,nullptr,FALSE);
    } else if(msg==WM_MOUSELEAVE||msg==WM_SETFOCUS||msg==WM_KILLFOCUS)InvalidateRect(hwnd,nullptr,FALSE);
    else if(msg==WM_NCDESTROY)RemoveWindowSubclass(hwnd,ReminderButtonProc,1);
    return DefSubclassProc(hwnd,msg,wp,lp);
}
void DrawReminderButton(const DRAWITEMSTRUCT& item) {
    const bool close=item.CtlID==2,primary=item.CtlID==1,pressed=(item.itemState&ODS_SELECTED)!=0;
    POINT cursor{};GetCursorPos(&cursor);ScreenToClient(item.hwndItem,&cursor);
    const bool hover=PtInRect(&item.rcItem,cursor)!=FALSE;
    const COLORREF fill=primary?(pressed?RGB(55,55,60):hover?RGB(42,42,46):RGB(26,26,29)):
        pressed?RGB(229,229,232):hover?RGB(239,239,242):close?RGB(255,255,255):RGB(246,246,248);
    FillRect(item.hDC,&item.rcItem,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    Rounded(item.hDC,item.rcItem,Px(close?8:10),fill,primary?fill:close?fill:RGB(233,233,236));
    if(close) {
        Gdiplus::Graphics g(item.hDC);g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Pen pen(Gdiplus::Color(255,110,110,116),1.5f*reminder.dpi/96);
        const int x=(item.rcItem.right-item.rcItem.left)/2,y=(item.rcItem.bottom-item.rcItem.top)/2,r=Px(4);
        g.DrawLine(&pen,x-r,y-r,x+r,y+r);g.DrawLine(&pen,x+r,y-r,x-r,y+r);
    } else {
        wchar_t text[32]{};GetWindowTextW(item.hwndItem,text,32);
        Label(item.hDC,text,item.rcItem,reminder.label,primary?RGB(255,255,255):RGB(80,80,86),DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
    }
    if(item.itemState&ODS_FOCUS){RECT focus=item.rcItem;InflateRect(&focus,-Px(4),-Px(4));DrawFocusRect(item.hDC,&focus);}
}
void LayoutReminder(HWND hwnd,RECT work) {
    reminder.work=work;reminder.dpi=GetDpiForWindow(hwnd);if(!reminder.dpi)reminder.dpi=96;
    ReleaseReminderFonts();
    auto font=[](int size,int weight){return CreateFontW(-Px(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");};
    reminder.label=font(13,FW_MEDIUM);reminder.body=font(18,FW_MEDIUM);reminder.smallFont=font(12,FW_NORMAL);
    reminder.width=(std::min)(Px(440),static_cast<int>(work.right-work.left)-Px(24));
    reminder.content={Px(24),Px(64),reminder.width-Px(24),0};
    HDC dc=GetDC(hwnd);auto old=SelectObject(dc,reminder.body);
    RECT measure{0,0,reminder.content.right-reminder.content.left,0};
    DrawTextW(dc,tasks[reminding].text.c_str(),-1,&measure,DT_CALCRECT|DT_WORDBREAK|DT_EDITCONTROL|DT_NOPREFIX);
    SelectObject(dc,old);ReleaseDC(hwnd,dc);
    reminder.textHeight=measure.bottom;
    const int maxBody=(std::max)(Px(28),(std::min)(Px(144),static_cast<int>(work.bottom-work.top)-Px(210)));
    reminder.content.bottom=reminder.content.top+std::clamp(reminder.textHeight,Px(28),maxBody);
    reminder.height=reminder.content.bottom+Px(112);
    reminder.scroll=std::clamp(reminder.scroll,0,(std::max)(0,reminder.textHeight-static_cast<int>(reminder.content.bottom-reminder.content.top)));
    reminder.targetX=work.left+(work.right-work.left-reminder.width)/2;reminder.targetY=work.top+Px(20);
    SetWindowPos(hwnd,nullptr,reminder.targetX,reminder.targetY,reminder.width,reminder.height,SWP_NOZORDER|SWP_NOACTIVATE);
    HRGN region=CreateRoundRectRgn(0,0,reminder.width+1,reminder.height+1,Px(32),Px(32));
    if(!SetWindowRgn(hwnd,region,TRUE))DeleteObject(region);
    const int footer=reminder.height-Px(56);
    SetWindowPos(GetDlgItem(hwnd,2),nullptr,reminder.width-Px(48),Px(17),Px(30),Px(30),SWP_NOZORDER|SWP_NOACTIVATE);
    SetWindowPos(GetDlgItem(hwnd,3),nullptr,Px(24),footer,Px(104),Px(36),SWP_NOZORDER|SWP_NOACTIVATE);
    SetWindowPos(GetDlgItem(hwnd,1),nullptr,reminder.width-Px(120),footer,Px(96),Px(36),SWP_NOZORDER|SWP_NOACTIVATE);
    InvalidateRect(hwnd,nullptr,FALSE);
}
LRESULT CALLBACK ReminderProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg==WM_COMMAND&&LOWORD(wp)>=1&&LOWORD(wp)<=3) {
        if(Dismiss(LOWORD(wp)==1))DestroyWindow(hwnd);return 0;
    }
    if(msg==WM_CLOSE){if(Dismiss(false))DestroyWindow(hwnd);return 0;}
    if(msg==WM_DRAWITEM){DrawReminderButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));return TRUE;}
    if(msg==WM_ERASEBKGND)return 1;
    if(msg==WM_PAINT){PAINTSTRUCT ps{};HDC dc=BeginPaint(hwnd,&ps);PaintReminder(dc);EndPaint(hwnd,&ps);return 0;}
    if(msg==WM_PRINTCLIENT){PaintReminder(reinterpret_cast<HDC>(wp));return 0;}
    if(msg==WM_MOUSEWHEEL){ScrollReminder(-GET_WHEEL_DELTA_WPARAM(wp)*Px(60)/WHEEL_DELTA);return 0;}
    if(msg==WM_KEYDOWN) {
        if(wp==VK_DOWN||wp==VK_NEXT)ScrollReminder(Px(wp==VK_DOWN?24:100));
        else if(wp==VK_UP||wp==VK_PRIOR)ScrollReminder(-Px(wp==VK_UP?24:100));
        return 0;
    }
    if(msg==WM_LBUTTONDOWN&&reminder.textHeight>reminder.content.bottom-reminder.content.top) {
        RECT hit=ScrollTrack();InflateRect(&hit,Px(6),0);POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        if(PtInRect(&hit,point)) {
            RECT thumb=ScrollThumb();if(point.y<thumb.top)ScrollReminder(-Px(100));else if(point.y>thumb.bottom)ScrollReminder(Px(100));
            reminder.dragY=point.y;reminder.dragScroll=reminder.scroll;SetCapture(hwnd);return 0;
        }
    }
    if(msg==WM_MOUSEMOVE&&GetCapture()==hwnd&&reminder.dragY>=0) {
        RECT thumb=ScrollThumb();const int visible=reminder.content.bottom-reminder.content.top;
        const int target=reminder.dragScroll+MulDiv(GET_Y_LPARAM(lp)-reminder.dragY,reminder.textHeight-visible,(std::max)(1,visible-static_cast<int>(thumb.bottom-thumb.top)));
        ScrollReminder(target-reminder.scroll);return 0;
    }
    if(msg==WM_LBUTTONUP&&GetCapture()==hwnd){ReleaseCapture();reminder.dragY=-1;return 0;}
    if(msg==WM_CAPTURECHANGED){reminder.dragY=-1;return 0;}
    if(msg==WM_TIMER&&wp==2) {
        const double t=(std::min)(1.0,static_cast<double>(GetTickCount64()-reminder.animationStart)/180.0);
        const double eased=1-(1-t)*(1-t)*(1-t);
        SetLayeredWindowAttributes(hwnd,0,static_cast<BYTE>(220+35*eased),LWA_ALPHA);
        SetWindowPos(hwnd,nullptr,reminder.targetX,reminder.targetY-Px(static_cast<int>(8*(1-eased))),0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        if(t>=1)KillTimer(hwnd,2);return 0;
    }
    if(msg==WM_DPICHANGED||msg==WM_DISPLAYCHANGE||msg==WM_SETTINGCHANGE) {
        KillTimer(hwnd,2);SetLayeredWindowAttributes(hwnd,0,255,LWA_ALPHA);
        MONITORINFO monitor{sizeof(monitor)};
        if(GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor))LayoutReminder(hwnd,monitor.rcWork);
        return 0;
    }
    if(msg==WM_DESTROY){KillTimer(hwnd,2);ReleaseReminderFonts();popup=nullptr;reminder.scroll=0;reminder.dragY=-1;PostMessageW(scheduler,WM_APP,0,0);return 0;}
    return DefWindowProcW(hwnd,msg,wp,lp);
}
void CheckDue() {
    const auto now=Now();
    if(popup) {
        const int queued=PendingReminderCount(now);
        if(queued!=reminder.queued){reminder.queued=queued;RECT header{0,0,reminder.width,Px(50)};InvalidateRect(popup,&header,FALSE);}
        return;
    }
    int next=-1;
    for(size_t i=0;i<tasks.size();++i)
        if(IsDue(tasks[i],now)&&(next<0||tasks[i].due<tasks[next].due))next=static_cast<int>(i);
    if(next<0)return;
    RECT work{};POINT cursor{};GetCursorPos(&cursor);MONITORINFO monitor{sizeof(monitor)};
    if(GetMonitorInfoW(MonitorFromPoint(cursor,MONITOR_DEFAULTTOPRIMARY),&monitor))work=monitor.rcWork;
    else SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    reminding=next;reminder.scroll=0;reminder.queued=PendingReminderCount(now);
    popup=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_LAYERED|WS_EX_CONTROLPARENT,PopupClass,L"待办提醒 · nestlone-D",
        WS_POPUP|WS_SYSMENU|WS_CLIPCHILDREN,work.left+(work.right-work.left-440)/2,work.top+20,440,220,
        scheduler,nullptr,GetModuleHandleW(nullptr),nullptr);
    if(!popup){reminding=-1;return;}
    SetWindowTextW(popup,(L"待办提醒："+tasks[next].text).c_str());
    auto add=[&](const wchar_t* text,int id) {
        HWND control=CreateWindowW(L"BUTTON",text,WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_OWNERDRAW,0,0,30,30,popup,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),nullptr,nullptr);
        SetWindowSubclass(control,ReminderButtonProc,1,0);
    };
    add(L"关闭提醒",2);add(L"关闭提醒",3);add(L"完成",1);
    LayoutReminder(popup,work);
    BOOL animations=TRUE;SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&animations,0);
    SetLayeredWindowAttributes(popup,0,animations?220:255,LWA_ALPHA);
    if(animations)SetWindowPos(popup,nullptr,reminder.targetX,reminder.targetY-Px(8),0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    ShowWindow(popup,SW_SHOWNOACTIVATE);
    if(animations){reminder.animationStart=GetTickCount64();SetTimer(popup,2,16,nullptr);}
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
            if(editing>=0)task.id=tasks[editing].id;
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
    if(wcscmp(name,PopupClass)==0)wc.style=CS_DROPSHADOW;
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
bool ProcessTodoMessage(MSG& message) {
    if(!popup||(message.hwnd!=popup&&!IsChild(popup,message.hwnd)))return false;
    if(message.message==WM_KEYDOWN&&(message.wParam==VK_NEXT||message.wParam==VK_PRIOR)) {
        ScrollReminder(Px(message.wParam==VK_NEXT?100:-100));return true;
    }
    return IsDialogMessageW(popup,&message)!=FALSE;
}
ApiResponse HandleTodoApi(const std::string& method,const std::string& path,const std::string& body) {
    auto error=[](int status,const char* code){return ApiResponse{status,std::string("{\"error\":\"")+code+"\"}"};};
    if(!scheduler)return error(503,"todos_unavailable");
    auto json=[](const Task& task) {
        return std::string("{\"id\":")+api::Quote(task.id)+",\"title\":"+api::Quote(task.text)+",\"remind_at\":"+api::Quote(api::Iso(task.due))+
            ",\"completed\":"+(task.completed?"true":"false")+",\"acknowledged\":"+(task.acknowledged?"true":"false")+"}";
    };
    if(path=="/v1/health"&&method=="GET") {
        TIME_ZONE_INFORMATION zone{};const DWORD kind=GetTimeZoneInformation(&zone);
        const LONG bias=zone.Bias+(kind==TIME_ZONE_ID_DAYLIGHT?zone.DaylightBias:zone.StandardBias);
        return {200,"{\"service\":\"nestlone-D\",\"api_version\":1,\"server_time\":"+api::Quote(api::Iso(Now()))+
            ",\"utc_offset_minutes\":"+std::to_string(-bias)+"}"};
    }
    const bool collection=path=="/v1/todos";
    if(!collection&&path.rfind("/v1/todos/",0)!=0)return error(404,"not_found");
    int index=-1;
    if(!collection) {
        std::wstring id;if(!api::Wide(path.substr(10),id))return error(400,"invalid_id");
        for(size_t i=0;i<tasks.size();++i)if(tasks[i].id==id){index=static_cast<int>(i);break;}
        if(index<0)return error(404,"not_found");
    }
    if(method=="GET") {
        if(!collection)return {200,json(tasks[index])};
        std::string out="{\"todos\":[";
        for(const auto& task:tasks){if(out.back()!='[')out+=',';out+=json(task);}
        return {200,out+"]}"};
    }
    if(method=="DELETE"&&!collection) {
        if(popup)return error(409,"dismiss_active_reminder_first");
        if(!body.empty())return error(400,"unexpected_body");
        auto previous=tasks;tasks.erase(tasks.begin()+index);
        if(!Store()){tasks=std::move(previous);return error(500,"save_failed");}
        if(page){if(editing==index)Editor(-1);else if(editing>index)--editing;Refresh();}
        return {200,"{\"deleted\":true}"};
    }
    if((method!="POST"||!collection)&&(method!="PATCH"||collection))return error(405,"method_not_allowed");
    api::Object fields;if(!api::Parse(body,fields)||fields.empty())return error(400,"invalid_json_object");
    for(const auto& [key,value]:fields) {
        (void)value;
        if(key!=L"title"&&key!=L"remind_at"&&key!=L"completed"&&key!=L"request_id")return error(400,"unknown_field");
    }
    const bool create=method=="POST";
    if(create&&(!fields.count(L"title")||!fields.count(L"remind_at")||fields.count(L"completed")))return error(400,"title_and_remind_at_required");
    if(!create&&fields.count(L"request_id"))return error(400,"request_id_is_immutable");
    Task updated=create?Task{}:tasks[index];
    if(fields.count(L"title")) {
        auto text=std::get_if<std::wstring>(&fields[L"title"]);
        if(!text||text->empty()||text->size()>1000||text->find_first_not_of(L" \t\r\n")==std::wstring::npos)return error(400,"invalid_title");
        for(wchar_t c:*text)if(c<32&&c!=L'\n'&&c!=L'\r'&&c!=L'\t')return error(400,"invalid_title");
        updated.text=*text;
    }
    if(fields.count(L"remind_at")) {
        auto text=std::get_if<std::wstring>(&fields[L"remind_at"]);
        if(!text||!api::Time(*text,updated.due))return error(400,"future_rfc3339_time_required");
        updated.acknowledged=false;updated.completed=false;
    }
    if(fields.count(L"completed")) {
        auto done=std::get_if<bool>(&fields[L"completed"]);if(!done)return error(400,"completed_must_be_boolean");
        updated.completed=*done;updated.acknowledged=*done;
    }
    if(create&&fields.count(L"request_id")) {
        auto id=std::get_if<std::wstring>(&fields[L"request_id"]);
        if(!id||id->empty()||id->size()>64||id->find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")!=std::wstring::npos)return error(400,"invalid_request_id");
        updated.id=L"api-"+*id;
        for(const auto& existing:tasks)if(existing.id==updated.id) {
            if(existing.text==updated.text&&existing.due==updated.due)return {200,json(existing)};
            return error(409,"request_id_conflict");
        }
    }
    if(create&&tasks.size()>=10000)return error(409,"todo_limit_reached");
    if(fields.count(L"remind_at")&&updated.due<=Now())return error(400,"future_rfc3339_time_required");
    if(!create&&popup&&index==reminding&&(fields.count(L"title")||fields.count(L"remind_at")||!updated.completed))return error(409,"dismiss_active_reminder_first");
    auto previous=tasks;
    if(create)tasks.push_back(updated);else tasks[index]=updated;
    if(!Store()){tasks=std::move(previous);return error(500,"save_failed");}
    if(!create&&popup&&index==reminding){reminding=-1;DestroyWindow(popup);}
    if(page){if(!create&&editing==index)Editor(index);Refresh();}CheckDue();
    return {create?201:200,json(updated)};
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
bool SaveReminderPreview(const wchar_t* path) {
    HDC screen=GetDC(popup),dc=CreateCompatibleDC(screen);
    HBITMAP bitmap=CreateCompatibleBitmap(screen,reminder.width,reminder.height);
    auto old=SelectObject(dc,bitmap);PaintReminder(dc);
    for(int id:{1,2,3}) {
        HWND button=GetDlgItem(popup,id);RECT rect{};GetWindowRect(button,&rect);
        MapWindowPoints(nullptr,popup,reinterpret_cast<POINT*>(&rect),2);
        const int saved=SaveDC(dc);SetViewportOrgEx(dc,rect.left,rect.top,nullptr);
        DRAWITEMSTRUCT item{};item.CtlID=id;item.hwndItem=button;item.hDC=dc;
        item.rcItem={0,0,rect.right-rect.left,rect.bottom-rect.top};DrawReminderButton(item);RestoreDC(dc,saved);
    }
    SelectObject(dc,old);
    Gdiplus::Bitmap image(bitmap,nullptr);
    const CLSID png={0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0x00,0x00,0xf8,0x1e,0xf3,0x2e}};
    const bool ok=image.Save(path,&png,nullptr)==Gdiplus::Ok;
    DeleteObject(bitmap);DeleteDC(dc);ReleaseDC(popup,screen);return ok;
}
bool RunTodoRegressionChecks() {
    if(scheduler||page||popup)return false;
    const auto original=tasks;
    testStore=std::filesystem::absolute(L"build/todo-regression.dat");
    const uint64_t now=Now();
    Task due{L"测试 \"待办\"\n第二行",now-10000000,false,false};
    bool ok=IsDue(due,now);
    // Exercise the previous release's storage format before writing new data.
    {
        std::ofstream legacy(testStore,std::ios::binary|std::ios::trunc);
        const uint32_t magic=0x314f4454,count=1,length=static_cast<uint32_t>(due.text.size());const uint8_t flags=3;
        legacy.write(reinterpret_cast<const char*>(&magic),4);legacy.write(reinterpret_cast<const char*>(&count),4);
        legacy.write(reinterpret_cast<const char*>(&due.due),8);legacy.write(reinterpret_cast<const char*>(&flags),1);
        legacy.write(reinterpret_cast<const char*>(&length),4);legacy.write(reinterpret_cast<const char*>(due.text.data()),length*sizeof(wchar_t));
    }
    ok=Load()&&tasks.size()==1&&tasks[0].text==due.text&&tasks[0].completed&&tasks[0].acknowledged&&ok;
    const std::wstring migratedId=tasks.empty()?L"":tasks[0].id;
    tasks.clear();ok=Load()&&tasks.size()==1&&tasks[0].id==migratedId&&ok;
    auto future=due;future.due=now+10000000;ok=ok&&!IsDue(future,now);
    auto complete=due;complete.completed=true;ok=ok&&!IsDue(complete,now);
    auto acknowledged=due;acknowledged.acknowledged=true;ok=ok&&!IsDue(acknowledged,now);
    tasks={due,complete,acknowledged,due};for(auto& task:tasks)task.id=NewTaskId();ok=Store()&&ok;
    tasks.clear();ok=Load()&&ok;
    ok=ok&&tasks.size()==4&&tasks[0].text==due.text&&tasks[0].due==due.due&&
        tasks[1].completed&&tasks[2].acknowledged;
    InitializeTodos(nullptr);
    CheckDue();const HWND first=popup;
    ok=ok&&first&&reminding==0;
    ok=ok&&!(GetWindowLongPtrW(popup,GWL_STYLE)&WS_CAPTION)&&reminder.queued==1&&
        !FindWindowExW(popup,nullptr,L"EDIT",nullptr);
    HRGN region=CreateRectRgn(0,0,0,0);ok=ok&&GetWindowRgn(popup,region)!=ERROR;DeleteObject(region);
    ok=SaveReminderPreview(L"build/todo-card-preview.png")&&ok;
    tasks[1].completed=false;CheckDue();ok=ok&&popup==first&&reminder.queued==2;
    tasks[1].completed=true;CheckDue();ok=ok&&reminder.queued==1;
    reminder.animationStart=GetTickCount64()-1000;SendMessageW(popup,WM_TIMER,2,0);
    BYTE opacity=0;DWORD flags=0;
    ok=ok&&GetLayeredWindowAttributes(popup,nullptr,&opacity,&flags)&&opacity==255;
    const int shortHeight=reminder.height;
    tasks[0].text=std::wstring(600,L'宽')+L"\n末尾";
    LayoutReminder(popup,reminder.work);
    ok=ok&&reminder.height>shortHeight&&reminder.textHeight>reminder.content.bottom-reminder.content.top;
    MSG scrollMessage{};scrollMessage.hwnd=GetDlgItem(popup,1);scrollMessage.message=WM_KEYDOWN;scrollMessage.wParam=VK_NEXT;
    ok=ProcessTodoMessage(scrollMessage)&&reminder.scroll>0&&ok;
    ScrollReminder(100000);
    ok=ok&&reminder.scroll==reminder.textHeight-(reminder.content.bottom-reminder.content.top);
    ok=SaveReminderPreview(L"build/todo-card-long-preview.png")&&ok;
    ScrollReminder(-100000);ok=ok&&reminder.scroll==0;
    tasks[0].text=due.text;LayoutReminder(popup,reminder.work);
    CheckDue();ok=ok&&popup==first&&!tasks[0].acknowledged;
    ShutdownTodos();
    ok=ok&&!tasks[0].acknowledged; // Exiting does not silently dismiss a reminder.
    InitializeTodos(nullptr);CheckDue();ok=ok&&popup&&reminding==0;
    if(popup)SendMessageW(popup,WM_CLOSE,0,0);
    ok=ok&&tasks[0].acknowledged&&!tasks[0].completed&&!popup;
    CheckDue();ok=ok&&popup&&reminding==3;
    ok=ok&&reminder.queued==0;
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
    DestroyWindow(page);
    ok=RunLocalApiRegressionChecks()&&ok;
    CreateTodoPage(scheduler,uiFont);SetDlgItemTextW(page,Text,L"未保存草稿");
    const auto request=std::string("{\"title\":\"due check\",\"remind_at\":")+api::Quote(api::Iso(Now()+3600ULL*10000000))+",\"request_id\":\"due-check\"}";
    ok=HandleTodoApi("POST","/v1/todos",request).status==201&&ok;
    wchar_t draft[32]{};GetDlgItemTextW(page,Text,draft,32);
    ok=ok&&std::wstring(draft)==L"未保存草稿";
    DestroyWindow(page);
    if(tasks.size()==5) {
        const auto id=tasks.back().id;
        tasks.back().due=Now()-10000000;Store();CheckDue();
        ok=ok&&popup&&reminding==4;
        ok=HandleTodoApi("PATCH","/v1/todos/"+api::Utf8(id),"{\"completed\":true}").status==200&&ok;
        ok=ok&&!popup&&tasks.back().completed;
        ok=HandleTodoApi("DELETE","/v1/todos/"+api::Utf8(id),"").status==200&&ok;
    } else ok=false;
    const auto savedPath=testStore;
    testStore=savedPath/L"child.dat"; // A file cannot be used as a directory: deterministic save failure.
    const size_t previousCount=tasks.size();
    ok=HandleTodoApi("POST","/v1/todos",request).status==500&&tasks.size()==previousCount&&ok;
    testStore=savedPath;
    std::vector<std::wstring> previousIds;for(const auto& task:tasks)previousIds.push_back(task.id);
    tasks.clear();ok=Load()&&tasks.size()==previousIds.size()&&ok;
    for(size_t i=0;i<tasks.size()&&i<previousIds.size();++i)ok=(tasks[i].id==previousIds[i])&&ok;
    ShutdownTodos();
    // Truncated data must not replace a valid in-memory collection.
    {std::ofstream corrupt(testStore,std::ios::binary|std::ios::trunc);corrupt.put('x');}
    ok=!Load()&&tasks.size()==4&&ok;
    std::error_code error;std::filesystem::remove(testStore,error);
    std::filesystem::remove(testStore.wstring()+L".pre-api",error);
    testStore.clear();tasks=original;return ok;
}
#endif
}

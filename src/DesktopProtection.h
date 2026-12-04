#pragma once
#include <windows.h>
namespace nestlone {
bool ProtectDesktop(HWND listview,HWND surface);
void DesktopProtectionHeartbeat();
bool DesktopProtectionFailed();
void DisarmDesktopProtection();
void ShutdownDesktopProtection();
int DesktopGuard(const wchar_t* arguments);
enum class DesktopOperation : LONG {Idle,DragData,DropTarget,DropEnter,DropOver,DropCommit,ContextMenu,Shortcut};
class DesktopOperationScope {
    LONG previous=0;
public:
    explicit DesktopOperationScope(DesktopOperation operation);
    ~DesktopOperationScope();
};
#ifdef DESKBOX_TESTING
bool RunDesktopProtectionChecks();
int DesktopProtectionTestOwner(const wchar_t* arguments);
#endif
}

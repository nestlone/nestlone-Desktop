#pragma once
#include <windows.h>

namespace nestlone {
// Scheduler lifetime is independent of the settings window and desktop canvas.
void InitializeTodos(HWND owner);
void ShutdownTodos();
bool ProcessTodoMessage(MSG& message);
HWND CreateTodoPage(HWND parent, HFONT font);
#ifdef DESKBOX_TESTING
bool RunTodoRegressionChecks();
#endif
}

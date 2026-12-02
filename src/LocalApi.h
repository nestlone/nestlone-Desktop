#pragma once
#include <windows.h>
#include <string>
namespace nestlone {
struct ApiResponse {int status=200;std::string body;};
void InitializeLocalApi(HWND owner);
void ShutdownLocalApi();
HWND CreateApiPage(HWND parent,HFONT font);
ApiResponse HandleTodoApi(const std::string& method,const std::string& path,const std::string& body);
#ifdef DESKBOX_TESTING
bool RunLocalApiRegressionChecks();
#endif
}

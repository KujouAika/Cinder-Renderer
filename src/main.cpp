#include "Application/Application.h"
#include "Core/Macro.h"

#if defined(_WIN32) && defined(_DEBUG)
#include <crtdbg.h>
#endif

int main(int argc, char* argv[])
{
#if defined(_WIN32) && defined(_DEBUG)
    // 核心修正：将断言（Assertion）重定向到标准错误流（stderr），而不是弹出窗口
    // Core Fix: Redirect assertions to stderr instead of opening a popup window
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif

    try {
        FApplication App;
        try {
            App.Init();
        }
        catch (const std::exception& e) {
            std::cerr << "Initialization Error: " << e.what() << std::endl;
            return -1;
        }
        App.Run();
    }
    catch (const std::exception& e) {
        std::cerr << "Critical Error: " << e.what() << std::endl;
        return -1;
    }

    return 0;
}
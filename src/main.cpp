#include <unknwn.h>
#include <windows.h>
#include <winrt/base.h>
#include "core/GlintApp.h"

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Single-instance check: if Glint is already running, toggle it open/closed and exit
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\Glint_SingleInstance_Mutex_v1");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(GlintApp::kMainWindowClass, nullptr)) {
            PostMessageW(existing, GlintApp::wakeMessageId(), 0, 0);
        }
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    winrt::init_apartment(winrt::apartment_type::single_threaded);

    GlintApp app;
    int exitCode = 0;
    if (app.initialize(hInst, true)) {
        exitCode = app.run();
    }

    if (mutex) CloseHandle(mutex);
    return exitCode;
}
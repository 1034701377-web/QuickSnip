#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "common/gdi_utils.h"
#include "app/tray_app.h"

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    // Enable Per-Monitor DPI Awareness v2 before creating any windows
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const bool silentStart = (lpCmdLine && wcsstr(lpCmdLine, L"--silent") != nullptr);

    // Single-instance guard
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\QuickSnip_SingleInstance_Mutex_v1");
    if (!hMutex) {
        return 1;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!silentStart) {
            HWND existing = nullptr;
            for (int attempt = 0; attempt < 15; ++attempt) {
                existing = FindWindowW(L"QuickSnipTrayMsgWnd", nullptr);
                if (existing) break;
                Sleep(20);
            }
            if (existing) {
                PostMessageW(existing, WM_APP + 101, 0, 0);
            }
        }
        CloseHandle(hMutex);
        return 0;
    }

    qs::TrayApp app;
    int exitCode = 0;
    if (app.initialize(hInstance, silentStart)) {
        exitCode = app.runMessageLoop();
    } else {
        exitCode = 2;
    }
    app.shutdown();
    qs::shutdownGdiPlus();

    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    return exitCode;
}

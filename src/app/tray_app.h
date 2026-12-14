#pragma once

#include "common/types.h"
#include "editor/overlay_window.h"
#include "capture/scroll_capture.h"
#include "features/pin_window.h"
#include <memory>

namespace qs {

class TrayApp {
public:
    TrayApp();
    ~TrayApp();

    bool initialize(HINSTANCE hInst, bool silentStart = false);
    int runMessageLoop();
    void shutdown();

    // Persistence & Windows Startup helpers (also unit-testable)
    static std::wstring settingsFilePath();
    static AppSettings loadSettings();
    static bool saveSettings(const AppSettings& s);
    static bool isAutoStartEnabled();
    static bool setAutoStartEnabled(bool enable);

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void createTrayIcon();
    void removeTrayIcon();
    void updateTrayTooltip();
    void showBalloon(const std::wstring& title, const std::wstring& message);
    void showTrayContextMenu();

    bool registerCaptureHotkey();
    void unregisterCaptureHotkey();

    void triggerScreenshot();
    void triggerPinClipboard();
    void triggerOpenSettings();

    void ensureUiReady();
    HICON createAppIcon();

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON trayIcon_ = nullptr;
    bool trayAdded_ = false;
    bool hotkeyRegistered_ = false;
    int activeHotkeyId_ = 1;
    int trayRetryCount_ = 0;
    bool pendingHotkeyFailBalloon_ = false;
    bool uiReady_ = false;
    bool comInitialized_ = false;

    AppSettings settings_;
    std::unique_ptr<OverlayWindow> overlay_;
    std::unique_ptr<ScrollCaptureController> scrollCapture_;
    PinManager pinManager_;
};

} // namespace qs

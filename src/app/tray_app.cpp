#include "app/tray_app.h"
#include "app/settings_dialog.h"
#include "common/gdi_utils.h"
#include "features/ocr_engine.h"
#include "resources/resource.h"

#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cwchar>

namespace qs {

namespace {

constexpr wchar_t kTrayWndClass[] = L"QuickSnipTrayMsgWnd";
constexpr wchar_t kRunRegSubkey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunRegValue[] = L"QuickSnip";

constexpr UINT kTrayIconId = 1;
constexpr int kCaptureHotkeyId1 = 1;
constexpr int kCaptureHotkeyId2 = 2;
constexpr UINT_PTR kIdleTrimTimerId = 1;
constexpr UINT_PTR kTrayRetryTimerId = 2;
constexpr int kMaxTrayRetries = 30;
constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT WM_TRIGGER_CAPTURE_INSTANCE = WM_APP + 101;

enum TrayMenuCmd : UINT {
    ID_TRAY_CAPTURE = 2001,
    ID_TRAY_PIN_CLIP = 2002,
    ID_TRAY_AUTOSTART = 2003,
    ID_TRAY_SETTINGS = 2004,
    ID_TRAY_EXIT = 2005
};

UINT g_taskbarCreatedMsg = 0;
bool g_settingsOpen = false;

std::wstring getIniDir() {
    wchar_t appData[MAX_PATH] = {};
    if (SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appData) == S_OK && appData[0] != L'\0') {
        return std::wstring(appData) + L"\\QuickSnip";
    }
    return L".";
}

DWORD encodeRgb(const ColorRGBA& c) {
    return (static_cast<DWORD>(c.r) << 16) |
           (static_cast<DWORD>(c.g) << 8) |
           static_cast<DWORD>(c.b);
}

ColorRGBA decodeRgb(DWORD val) {
    return ColorRGBA{
        static_cast<uint8_t>((val >> 16) & 0xFF),
        static_cast<uint8_t>((val >> 8) & 0xFF),
        static_cast<uint8_t>(val & 0xFF),
        255};
}

} // namespace

TrayApp::TrayApp() = default;

TrayApp::~TrayApp() {
    shutdown();
}

bool TrayApp::initialize(HINSTANCE hInst, bool silentStart) {
    hInst_ = hInst;

    const std::wstring iniPath = settingsFilePath();
    const bool firstRun = (GetFileAttributesW(iniPath.c_str()) == INVALID_FILE_ATTRIBUTES);

    settings_ = loadSettings();
    if (firstRun && settings_.autoStart) {
        if (setAutoStartEnabled(true)) {
            saveSettings(settings_);
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TrayApp::wndProc;
    wc.hInstance = hInst_;
    wc.lpszClassName = kTrayWndClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    if (g_taskbarCreatedMsg == 0) {
        g_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
    }

    // Use a top-level hidden window (parent nullptr, never shown) so TaskbarCreated and WM_ENDSESSION are delivered.
    hwnd_ = CreateWindowExW(
        0,
        kTrayWndClass,
        L"QuickSnipTray",
        WS_OVERLAPPED,
        0,
        0,
        0,
        0,
        nullptr,
        nullptr,
        hInst_,
        this);

    if (!hwnd_) {
        return false;
    }

    trayIcon_ = createAppIcon();
    createTrayIcon();
    if (!trayAdded_) {
        trayRetryCount_ = 0;
        SetTimer(hwnd_, kTrayRetryTimerId, 1000, nullptr);
    }

    const bool hkOk = registerCaptureHotkey();
    if (!hkOk) {
        if (trayAdded_) {
            const std::wstring hkStr = formatHotkey(settings_.hotkeyModifiers, settings_.hotkeyVk);
            showBalloon(L"快截QuickSnip", L"全局快捷键" + hkStr + L"已被占用，请在设置中修改");
        } else {
            pendingHotkeyFailBalloon_ = true;
        }
    } else if (!silentStart && trayAdded_) {
        const std::wstring hkStr = formatHotkey(settings_.hotkeyModifiers, settings_.hotkeyVk);
        showBalloon(L"快截QuickSnip", L"快截已在后台运行，随时按" + hkStr + L"截屏");
    }

    SetTimer(hwnd_, kIdleTrimTimerId, 2000, nullptr);
    return true;
}

int TrayApp::runMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void TrayApp::shutdown() {
    pinManager_.closeAll();
    if (scrollCapture_) {
        scrollCapture_->stopAndDestroy();
        scrollCapture_.reset();
    }
    if (overlay_) {
        overlay_->close();
        overlay_.reset();
    }
    unregisterCaptureHotkey();
    removeTrayIcon();

    if (hwnd_ && IsWindow(hwnd_)) {
        KillTimer(hwnd_, kIdleTrimTimerId);
        KillTimer(hwnd_, kTrayRetryTimerId);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (trayIcon_) {
        DestroyIcon(trayIcon_);
        trayIcon_ = nullptr;
    }
    if (comInitialized_) {
        CoUninitialize();
        comInitialized_ = false;
    }
}

std::wstring TrayApp::settingsFilePath() {
    return getIniDir() + L"\\settings.ini";
}

AppSettings TrayApp::loadSettings() {
    AppSettings s;
    const std::wstring path = settingsFilePath();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return s;
    }

    const wchar_t* sec = L"General";
    s.hotkeyModifiers = GetPrivateProfileIntW(sec, L"HotkeyModifiers", s.hotkeyModifiers, path.c_str());
    UINT vk = GetPrivateProfileIntW(sec, L"HotkeyVk", s.hotkeyVk, path.c_str());
    if (vk != 0) {
        s.hotkeyVk = vk;
    }
    s.autoStart = (GetPrivateProfileIntW(sec, L"AutoStart", s.autoStart ? 1 : 0, path.c_str()) != 0);

    wchar_t buf[1024] = {};
    GetPrivateProfileStringW(sec, L"LastSaveDir", L"", buf, 1024, path.c_str());
    s.lastSaveDir = buf;

    GetPrivateProfileStringW(sec, L"DefaultImageFormat", L"png", buf, 1024, path.c_str());
    if (buf[0] != L'\0') {
        s.defaultImageFormat = buf;
    }

    GetPrivateProfileStringW(sec, L"OcrLanguageTag", L"zh-Hans-CN", buf, 1024, path.c_str());
    if (buf[0] != L'\0') {
        s.ocrLanguageTag = buf;
    }

    const DWORD defaultRgb = encodeRgb(s.accentColor);
    const DWORD rgb = GetPrivateProfileIntW(sec, L"AccentColor", static_cast<INT>(defaultRgb), path.c_str());
    s.accentColor = decodeRgb(rgb);

    return s;
}

bool TrayApp::saveSettings(const AppSettings& s) {
    const std::wstring dir = getIniDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);

    const std::wstring path = settingsFilePath();
    const wchar_t* sec = L"General";

    bool ok = true;
    ok = ok && WritePrivateProfileStringW(sec, L"HotkeyModifiers", std::to_wstring(s.hotkeyModifiers).c_str(), path.c_str());
    ok = ok && WritePrivateProfileStringW(sec, L"HotkeyVk", std::to_wstring(s.hotkeyVk).c_str(), path.c_str());
    ok = ok && WritePrivateProfileStringW(sec, L"AutoStart", s.autoStart ? L"1" : L"0", path.c_str());
    ok = ok && WritePrivateProfileStringW(sec, L"LastSaveDir", s.lastSaveDir.c_str(), path.c_str());
    ok = ok && WritePrivateProfileStringW(sec, L"DefaultImageFormat", s.defaultImageFormat.c_str(), path.c_str());
    ok = ok && WritePrivateProfileStringW(sec, L"OcrLanguageTag", s.ocrLanguageTag.c_str(), path.c_str());
    ok = ok && WritePrivateProfileStringW(sec, L"AccentColor", std::to_wstring(encodeRgb(s.accentColor)).c_str(), path.c_str());
    return ok;
}

bool TrayApp::isAutoStartEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegSubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    wchar_t data[MAX_PATH * 2] = {};
    DWORD dataSize = sizeof(data);
    const LONG rc = RegQueryValueExW(hKey, kRunRegValue, nullptr, &type, reinterpret_cast<LPBYTE>(data), &dataSize);
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && data[0] != L'\0');
}

bool TrayApp::setAutoStartEnabled(bool enable) {
    HKEY hKey = nullptr;
    if (enable) {
        wchar_t exePath[MAX_PATH] = {};
        const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) {
            return false;
        }
        const std::wstring cmd = std::wstring(L"\"") + exePath + L"\" --silent";
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunRegSubkey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
            return false;
        }
        const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        const LONG rc = RegSetValueExW(hKey, kRunRegValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), bytes);
        RegCloseKey(hKey);
        return rc == ERROR_SUCCESS;
    }

    const LONG openRc = RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegSubkey, 0, KEY_SET_VALUE, &hKey);
    if (openRc == ERROR_FILE_NOT_FOUND) {
        return true;
    }
    if (openRc != ERROR_SUCCESS) {
        return false;
    }
    const LONG delRc = RegDeleteValueW(hKey, kRunRegValue);
    RegCloseKey(hKey);
    return (delRc == ERROR_SUCCESS || delRc == ERROR_FILE_NOT_FOUND);
}

LRESULT CALLBACK TrayApp::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto* self = static_cast<TrayApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) self->hwnd_ = hwnd;
        return TRUE;
    }

    auto* self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) {
        return self->handleMessage(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT TrayApp::handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_taskbarCreatedMsg != 0 && msg == g_taskbarCreatedMsg) {
        trayAdded_ = false;
        trayRetryCount_ = 0;
        createTrayIcon();
        if (!trayAdded_) {
            SetTimer(hwnd, kTrayRetryTimerId, 1000, nullptr);
        }
        return 0;
    }

    switch (msg) {
        case WM_HOTKEY:
            if (wp == static_cast<WPARAM>(activeHotkeyId_)) {
                triggerScreenshot();
            }
            return 0;

        case WM_TRIGGER_CAPTURE_INSTANCE:
            triggerScreenshot();
            return 0;

        case WM_TRAYICON:
            if (lp == WM_LBUTTONUP) {
                triggerScreenshot();
            } else if (lp == WM_RBUTTONUP) {
                showTrayContextMenu();
            }
            return 0;

        case WM_COMMAND: {
            const UINT cmd = LOWORD(wp);
            switch (cmd) {
                case ID_TRAY_CAPTURE:
                    triggerScreenshot();
                    break;
                case ID_TRAY_PIN_CLIP:
                    triggerPinClipboard();
                    break;
                case ID_TRAY_AUTOSTART: {
                    const bool next = !isAutoStartEnabled();
                    if (setAutoStartEnabled(next)) {
                        settings_.autoStart = next;
                        saveSettings(settings_);
                    }
                    break;
                }
                case ID_TRAY_SETTINGS:
                    triggerOpenSettings();
                    break;
                case ID_TRAY_EXIT:
                    PostQuitMessage(0);
                    break;
                default:
                    break;
            }
            return 0;
        }

        case WM_TIMER:
            if (wp == kIdleTrimTimerId) {
                KillTimer(hwnd, kIdleTrimTimerId);
                trimIdleMemory();
                return 0;
            }
            if (wp == kTrayRetryTimerId) {
                createTrayIcon();
                if (trayAdded_ || ++trayRetryCount_ >= kMaxTrayRetries) {
                    KillTimer(hwnd, kTrayRetryTimerId);
                }
                if (trayAdded_ && pendingHotkeyFailBalloon_) {
                    pendingHotkeyFailBalloon_ = false;
                    const std::wstring hkStr = formatHotkey(settings_.hotkeyModifiers, settings_.hotkeyVk);
                    showBalloon(L"快截QuickSnip", L"全局快捷键" + hkStr + L"已被占用，请在设置中修改");
                }
                return 0;
            }
            break;

        case WM_CLOSE:
            PostQuitMessage(0);
            return 0;

        case WM_ENDSESSION:
            if (wp != 0) {
                PostQuitMessage(0);
            }
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd, kIdleTrimTimerId);
            KillTimer(hwnd, kTrayRetryTimerId);
            removeTrayIcon();
            return 0;

        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (hwnd_ == hwnd) {
                hwnd_ = nullptr;
            }
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

void TrayApp::ensureUiReady() {
    if (uiReady_) return;

    if (!comInitialized_) {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        if (SUCCEEDED(hr)) {
            comInitialized_ = true;
        }
    }

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES | ICC_HOTKEY_CLASS};
    InitCommonControlsEx(&icc);

    ensureGdiPlusInitialized();
    uiReady_ = true;
}

HICON TrayApp::createAppIcon() {
    const bool isDefaultGreen =
        (settings_.accentColor.r == 7 &&
         settings_.accentColor.g == 193 &&
         settings_.accentColor.b == 96);

    if (isDefaultGreen) {
        HICON resIcon = static_cast<HICON>(LoadImageW(
            hInst_,
            MAKEINTRESOURCEW(IDI_APP_ICON),
            IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON),
            GetSystemMetrics(SM_CYSMICON),
            LR_DEFAULTCOLOR));
        if (resIcon) {
            return resIcon;
        }
        return CopyIcon(LoadIconW(nullptr, IDI_APPLICATION));
    }

    ensureUiReady();

    Gdiplus::Bitmap bmp(32, 32, PixelFormat32bppARGB);
    if (bmp.GetLastStatus() != Gdiplus::Ok) {
        return CopyIcon(LoadIconW(nullptr, IDI_APPLICATION));
    }

    {
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));

        Gdiplus::GraphicsPath bgPath;
        addRoundedRectPath(bgPath, 1.5f, 1.5f, 29.0f, 29.0f, 7.5f);
        Gdiplus::SolidBrush bgBrush(Gdiplus::Color(255, settings_.accentColor.r, settings_.accentColor.g, settings_.accentColor.b));
        g.FillPath(&bgBrush, &bgPath);

        Gdiplus::Pen cornerPen(Gdiplus::Color(255, 255, 255, 255), 2.6f);
        cornerPen.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapFlat);
        cornerPen.SetLineJoin(Gdiplus::LineJoinRound);

        // Four viewfinder brackets
        const Gdiplus::PointF tl[3] = {{8.0f, 13.0f}, {8.0f, 8.0f}, {13.0f, 8.0f}};
        const Gdiplus::PointF tr[3] = {{19.0f, 8.0f}, {24.0f, 8.0f}, {24.0f, 13.0f}};
        const Gdiplus::PointF br[3] = {{24.0f, 19.0f}, {24.0f, 24.0f}, {19.0f, 24.0f}};
        const Gdiplus::PointF bl[3] = {{13.0f, 24.0f}, {8.0f, 24.0f}, {8.0f, 19.0f}};
        g.DrawLines(&cornerPen, tl, 3);
        g.DrawLines(&cornerPen, tr, 3);
        g.DrawLines(&cornerPen, br, 3);
        g.DrawLines(&cornerPen, bl, 3);

        // Subtle center dot
        Gdiplus::SolidBrush dotBrush(Gdiplus::Color(240, 255, 255, 255));
        g.FillEllipse(&dotBrush, 14.0f, 14.0f, 4.0f, 4.0f);
    }

    HICON hIcon = nullptr;
    if (bmp.GetHICON(&hIcon) == Gdiplus::Ok && hIcon) {
        return hIcon;
    }
    return CopyIcon(LoadIconW(nullptr, IDI_APPLICATION));
}

void TrayApp::createTrayIcon() {
    if (!hwnd_ || trayAdded_) return;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon = trayIcon_;

    const std::wstring tip = L"快截QuickSnip(" + formatHotkey(settings_.hotkeyModifiers, settings_.hotkeyVk) + L"截图)";
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);

    trayAdded_ = (Shell_NotifyIconW(NIM_ADD, &nid) == TRUE);
}

void TrayApp::removeTrayIcon() {
    if (!hwnd_ || !trayAdded_) return;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    trayAdded_ = false;
}

void TrayApp::updateTrayTooltip() {
    if (!hwnd_ || !trayAdded_) return;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_TIP;

    const std::wstring tip = L"快截QuickSnip(" + formatHotkey(settings_.hotkeyModifiers, settings_.hotkeyVk) + L"截图)";
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayApp::showBalloon(const std::wstring& title, const std::wstring& message) {
    if (!hwnd_ || !trayAdded_) return;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    wcsncpy_s(nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, message.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayApp::showTrayContextMenu() {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    const std::wstring captureLabel =
        L"立即截屏(" + formatHotkey(settings_.hotkeyModifiers, settings_.hotkeyVk) + L")";
    const bool autoStart = isAutoStartEnabled();

    AppendMenuW(hMenu, MF_STRING, ID_TRAY_CAPTURE, captureLabel.c_str());
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_PIN_CLIP, L"贴图剪贴板内容");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING | (autoStart ? MF_CHECKED : MF_UNCHECKED), ID_TRAY_AUTOSTART, L"开机自动启动");
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_SETTINGS, L"设置...");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_EXIT, L"退出");

    SetMenuDefaultItem(hMenu, ID_TRAY_CAPTURE, FALSE);

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
}

bool TrayApp::registerCaptureHotkey() {
    if (!hwnd_) return false;
    unregisterCaptureHotkey();
    activeHotkeyId_ = kCaptureHotkeyId1;
    hotkeyRegistered_ = (RegisterHotKey(
        hwnd_,
        activeHotkeyId_,
        settings_.hotkeyModifiers | MOD_NOREPEAT,
        settings_.hotkeyVk) == TRUE);
    return hotkeyRegistered_;
}

void TrayApp::unregisterCaptureHotkey() {
    if (hwnd_ && hotkeyRegistered_) {
        UnregisterHotKey(hwnd_, activeHotkeyId_);
        hotkeyRegistered_ = false;
    }
}

void TrayApp::triggerScreenshot() {
    ensureUiReady();
    if (!overlay_) {
        overlay_ = std::make_unique<OverlayWindow>();
    }
    if (overlay_->isActive()) return;
    if (scrollCapture_ && scrollCapture_->isActive()) return;

    OverlayCallbacks cb;
    cb.onCopy = [this](const PixelBuffer& image) {
        copyImageToClipboard(hwnd_, image);
        trimIdleMemory();
    };
    cb.onSave = [this](const PixelBuffer& image) {
        if (saveImageWithDialog(hwnd_, image, settings_.lastSaveDir, settings_.defaultImageFormat)) {
            saveSettings(settings_);
        }
        trimIdleMemory();
    };
    cb.onPin = [this](const PixelBuffer& image) {
        POINT pt{};
        GetCursorPos(&pt);
        PointI pos{pt.x - image.width / 2, pt.y - image.height / 2};
        pinManager_.createPin(hInst_, image, pos, settings_.lastSaveDir);
        trimIdleMemory();
    };
    cb.onOcr = [this](const PixelBuffer& image) {
        showOcrResultWindow(hInst_, hwnd_, image, settings_.ocrLanguageTag);
        trimIdleMemory();
    };
    cb.onStartScrollCapture = [this](const RectI& screenRect) {
        if (!scrollCapture_) {
            scrollCapture_ = std::make_unique<ScrollCaptureController>();
        }
        ScrollCaptureCallbacks scCb;
        scCb.onFinished = [this](const PixelBuffer& image, ScrollFinishAction action) {
            switch (action) {
                case ScrollFinishAction::Copy:
                    copyImageToClipboard(hwnd_, image);
                    break;
                case ScrollFinishAction::Save:
                    if (saveImageWithDialog(hwnd_, image, settings_.lastSaveDir, settings_.defaultImageFormat)) {
                        saveSettings(settings_);
                    }
                    break;
                case ScrollFinishAction::Pin: {
                    POINT pt{};
                    GetCursorPos(&pt);
                    PointI pos{pt.x - image.width / 2, pt.y - image.height / 2};
                    pinManager_.createPin(hInst_, image, pos, settings_.lastSaveDir);
                    break;
                }
                case ScrollFinishAction::Cancel:
                default:
                    break;
            }
            trimIdleMemory();
        };
        scrollCapture_->start(hInst_, hwnd_, screenRect, std::move(scCb));
    };
    cb.onCopyColor = [this](const std::wstring& colorText) {
        if (copyTextToClipboard(hwnd_, colorText)) {
            showBalloon(L"快截QuickSnip", L"已复制色值" + colorText);
        }
        trimIdleMemory();
    };
    cb.onCancel = []() {
        trimIdleMemory();
    };

    overlay_->start(hInst_, hwnd_, settings_, std::move(cb));
}

void TrayApp::triggerPinClipboard() {
    ensureUiReady();
    PixelBuffer buf;
    if (!readImageFromClipboard(hwnd_, buf) || !buf.valid()) {
        showBalloon(L"快截QuickSnip", L"剪贴板中没有可用图片");
        trimIdleMemory();
        return;
    }

    RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int x = work.left + std::max(0, static_cast<int>(work.right - work.left - buf.width) / 2);
    const int y = work.top + std::max(0, static_cast<int>(work.bottom - work.top - buf.height) / 2);

    pinManager_.createPin(hInst_, std::move(buf), PointI{x, y}, settings_.lastSaveDir);
    trimIdleMemory();
}

void TrayApp::triggerOpenSettings() {
    if (g_settingsOpen) return;
    g_settingsOpen = true;
    ensureUiReady();

    AppSettings updated = settings_;
    if (showSettingsDialog(hInst_, hwnd_, updated)) {
        const bool hotkeyChanged =
            (updated.hotkeyModifiers != settings_.hotkeyModifiers ||
             updated.hotkeyVk != settings_.hotkeyVk);
        const bool accentChanged =
            (updated.accentColor.r != settings_.accentColor.r ||
             updated.accentColor.g != settings_.accentColor.g ||
             updated.accentColor.b != settings_.accentColor.b);

        if (hotkeyChanged) {
            const int candidateId = (activeHotkeyId_ == kCaptureHotkeyId1) ? kCaptureHotkeyId2 : kCaptureHotkeyId1;
            if (RegisterHotKey(hwnd_, candidateId, updated.hotkeyModifiers | MOD_NOREPEAT, updated.hotkeyVk) == TRUE) {
                if (hotkeyRegistered_) {
                    UnregisterHotKey(hwnd_, activeHotkeyId_);
                }
                activeHotkeyId_ = candidateId;
                hotkeyRegistered_ = true;
            } else {
                const std::wstring failedHk = formatHotkey(updated.hotkeyModifiers, updated.hotkeyVk);
                updated.hotkeyModifiers = settings_.hotkeyModifiers;
                updated.hotkeyVk = settings_.hotkeyVk;
                showBalloon(L"快截QuickSnip", L"全局快捷键" + failedHk + L"已被占用，已保留原快捷键");
            }
        }

        settings_ = std::move(updated);
        setAutoStartEnabled(settings_.autoStart);
        saveSettings(settings_);
        if (accentChanged) {
            HICON nextIcon = createAppIcon();
            if (nextIcon) {
                if (trayIcon_) DestroyIcon(trayIcon_);
                trayIcon_ = nextIcon;
                if (trayAdded_) {
                    NOTIFYICONDATAW nid{};
                    nid.cbSize = sizeof(nid);
                    nid.hWnd = hwnd_;
                    nid.uID = kTrayIconId;
                    nid.uFlags = NIF_ICON;
                    nid.hIcon = trayIcon_;
                    Shell_NotifyIconW(NIM_MODIFY, &nid);
                }
            }
        }
        updateTrayTooltip();
    }

    g_settingsOpen = false;
    trimIdleMemory();
}

} // namespace qs

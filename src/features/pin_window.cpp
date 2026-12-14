#include "features/pin_window.h"
#include "common/gdi_utils.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace qs {

namespace {

constexpr wchar_t kPinWndClass[] = L"QuickSnipPinWindow";
constexpr UINT_PTR kHudTimerId = 1;

enum PinMenuCmd : UINT {
    IDM_PIN_COPY = 1001,
    IDM_PIN_SAVE = 1002,
    IDM_PIN_RESET_SIZE = 1003,
    IDM_PIN_CLOSE = 1004,
    IDM_PIN_ALPHA_100 = 1010,
    IDM_PIN_ALPHA_85 = 1011,
    IDM_PIN_ALPHA_70 = 1012,
    IDM_PIN_ALPHA_50 = 1013
};

} // namespace

PinWindow::PinWindow(HINSTANCE hInst, PixelBuffer image, PointI initialPos, std::wstring& sharedLastSaveDir)
    : hInst_(hInst),
      image_(std::move(image)),
      initialPos_(initialPos),
      lastSaveDir_(sharedLastSaveDir) {}

PinWindow::~PinWindow() {
    if (hwnd_ && IsWindow(hwnd_)) {
        onClosed_ = nullptr;
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

bool PinWindow::create(std::function<void(PinWindow*)> onClosed) {
    if (!image_.valid()) return false;

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS | CS_DROPSHADOW;
        wc.lpfnWndProc = &PinWindow::wndProc;
        wc.hInstance = hInst_;
        wc.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
        wc.lpszClassName = kPinWndClass;
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            classRegistered = true;
        } else {
            return false;
        }
    }

    gdipBitmap_ = gdiplusBitmapFromBuffer(image_);
    if (!gdipBitmap_) return false;

    onClosed_ = std::move(onClosed);

    // Clamp initial dimensions to 85% of the target monitor work area if oversized.
    HMONITOR hMon = MonitorFromPoint(POINT{initialPos_.x, initialPos_.y}, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        work = mi.rcWork;
    }
    const int workW = std::max(200, static_cast<int>(work.right - work.left));
    const int workH = std::max(200, static_cast<int>(work.bottom - work.top));
    const float maxW = workW * 0.85f;
    const float maxH = workH * 0.85f;

    scale_ = 1.0f;
    if (image_.width > maxW || image_.height > maxH) {
        scale_ = std::max(0.2f, std::min(maxW / image_.width, maxH / image_.height));
    }

    const int winW = std::max(24, static_cast<int>(std::round(image_.width * scale_)));
    const int winH = std::max(24, static_cast<int>(std::round(image_.height * scale_)));

    int posX = initialPos_.x;
    int posY = initialPos_.y;
    if (posX + winW > work.right) posX = work.right - winW;
    if (posY + winH > work.bottom) posY = work.bottom - winH;
    if (posX < work.left) posX = work.left;
    if (posY < work.top) posY = work.top;

    HWND created = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        kPinWndClass,
        L"QuickSnipPin",
        WS_POPUP,
        posX,
        posY,
        winW,
        winH,
        nullptr,
        nullptr,
        hInst_,
        this);

    if (!created) {
        onClosed_ = nullptr;
        return false;
    }

    hwnd_ = created;
    SetLayeredWindowAttributes(hwnd_, 0, opacity_, LWA_ALPHA);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd_);
    return true;
}

void PinWindow::close() {
    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
    }
}

LRESULT CALLBACK PinWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto* self = static_cast<PinWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
        return TRUE;
    }

    auto* self = reinterpret_cast<PinWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    // Handle WM_CLOSE and WM_NCDESTROY directly here so no PinWindow member frame is on stack during destruction.
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (self) {
            self->hwnd_ = nullptr;
            if (self->modalDepth_ > 0) {
                self->pendingDestroy_ = true;
            } else {
                auto cb = std::move(self->onClosed_);
                if (cb) {
                    cb(self);
                }
            }
        }
        return 0;
    }

    if (self) {
        return self->handleMessage(msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT PinWindow::handleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd_, &ps);
            paint(hdc);
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd_);
            SetCapture(hwnd_);
            dragging_ = true;
            POINT cursor{};
            GetCursorPos(&cursor);
            RECT rc{};
            GetWindowRect(hwnd_, &rc);
            dragOffset_.x = cursor.x - rc.left;
            dragOffset_.y = cursor.y - rc.top;
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (dragging_) {
                POINT cursor{};
                GetCursorPos(&cursor);
                SetWindowPos(
                    hwnd_,
                    nullptr,
                    cursor.x - dragOffset_.x,
                    cursor.y - dragOffset_.y,
                    0,
                    0,
                    SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (dragging_) {
                dragging_ = false;
                ReleaseCapture();
            }
            return 0;
        }

        case WM_CAPTURECHANGED: {
            dragging_ = false;
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            return 0;
        }

        case WM_RBUTTONUP: {
            POINT pt{};
            GetCursorPos(&pt);
            showContextMenu(pt.x, pt.y);
            return 0;
        }

        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta == 0) return 0;

            if (GetKeyState(VK_CONTROL) & 0x8000) {
                const int step = (delta > 0) ? 15 : -15;
                const int nextAlpha = std::clamp(static_cast<int>(opacity_) + step, 50, 255);
                applyOpacity(static_cast<uint8_t>(nextAlpha));
                const int pct = static_cast<int>(std::round(opacity_ * 100.0f / 255.0f));
                showHudToast(L"透明度" + std::to_wstring(pct) + L"%");
            } else {
                POINT cursorScreen{};
                GetCursorPos(&cursorScreen);
                const float factor = std::pow(1.1f, static_cast<float>(delta) / 120.0f);
                const float nextScale = std::clamp(scale_ * factor, 0.2f, 5.0f);
                applyZoom(nextScale, cursorScreen);
                const int pct = static_cast<int>(std::round(scale_ * 100.0f));
                showHudToast(std::to_wstring(pct) + L"%");
            }
            return 0;
        }

        case WM_KEYDOWN: {
            if (wp == VK_ESCAPE) {
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                return 0;
            }
            if (GetKeyState(VK_CONTROL) & 0x8000) {
                if (wp == 'C') {
                    if (copyImageToClipboard(hwnd_, image_)) {
                        showHudToast(L"已复制");
                    }
                    return 0;
                }
                if (wp == 'S') {
                    ++modalDepth_;
                    const bool saved = saveImageWithDialog(hwnd_, image_, lastSaveDir_);
                    --modalDepth_;
                    if (pendingDestroy_ && modalDepth_ == 0) {
                        auto cb = std::move(onClosed_);
                        if (cb) cb(this);
                        return 0;
                    }
                    if (saved) {
                        showHudToast(L"已保存");
                    }
                    return 0;
                }
            }
            return 0;
        }

        case WM_TIMER: {
            if (wp == kHudTimerId) {
                KillTimer(hwnd_, kHudTimerId);
                showHud_ = false;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }

        case WM_DESTROY: {
            KillTimer(hwnd_, kHudTimerId);
            return 0;
        }

        default:
            break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

void PinWindow::paint(HDC hdc) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    HDC memDc = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldBmp = SelectObject(memDc, memBmp);

    {
        Gdiplus::Graphics g(memDc);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

        g.Clear(Gdiplus::Color(255, 255, 255, 255));
        if (gdipBitmap_) {
            g.DrawImage(gdipBitmap_.get(), Gdiplus::Rect(0, 0, w, h));
        }

        // Subtle 1px green border so pinned images stand out cleanly against windows behind them.
        Gdiplus::Pen borderPen(Gdiplus::Color(235, 7, 193, 96), 1.0f);
        g.DrawRectangle(&borderPen, 0.5f, 0.5f, static_cast<float>(w - 1), static_cast<float>(h - 1));

        if (showHud_ && !hudText_.empty() && w >= 60 && h >= 32) {
            const float dpiScale = getDpiScaleForWindow(hwnd_);
            Gdiplus::FontFamily fontFamily(L"Microsoft YaHei UI");
            Gdiplus::Font font(&fontFamily, 12.0f * dpiScale, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            Gdiplus::StringFormat fmt;
            fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
            fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);

            Gdiplus::RectF bounds;
            g.MeasureString(hudText_.c_str(), -1, &font, Gdiplus::PointF(0.0f, 0.0f), &bounds);

            const float padX = 12.0f * dpiScale;
            const float padY = 6.0f * dpiScale;
            const float pillW = std::min(static_cast<float>(w - 12), bounds.Width + padX * 2.0f);
            const float pillH = std::min(static_cast<float>(h - 12), bounds.Height + padY * 2.0f);
            const float pillX = (w - pillW) * 0.5f;
            const float pillY = (h - pillH) * 0.5f;

            Gdiplus::GraphicsPath pillPath;
            addRoundedRectPath(pillPath, pillX, pillY, pillW, pillH, pillH * 0.5f);
            Gdiplus::SolidBrush pillBrush(Gdiplus::Color(200, 24, 24, 28));
            g.FillPath(&pillBrush, &pillPath);

            Gdiplus::SolidBrush textBrush(Gdiplus::Color(255, 255, 255, 255));
            g.DrawString(hudText_.c_str(), -1, &font, Gdiplus::RectF(pillX, pillY, pillW, pillH), &fmt, &textBrush);
        }
    }

    BitBlt(hdc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
    SelectObject(memDc, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDc);
}

void PinWindow::applyZoom(float newScale, POINT anchorScreen) {
    RECT rc{};
    GetWindowRect(hwnd_, &rc);
    const int curW = std::max(1, static_cast<int>(rc.right - rc.left));
    const int curH = std::max(1, static_cast<int>(rc.bottom - rc.top));

    const float rx = std::clamp(static_cast<float>(anchorScreen.x - rc.left) / curW, 0.0f, 1.0f);
    const float ry = std::clamp(static_cast<float>(anchorScreen.y - rc.top) / curH, 0.0f, 1.0f);

    scale_ = newScale;
    const int nextW = std::max(24, static_cast<int>(std::round(image_.width * scale_)));
    const int nextH = std::max(24, static_cast<int>(std::round(image_.height * scale_)));
    const int nextX = anchorScreen.x - static_cast<int>(std::round(rx * nextW));
    const int nextY = anchorScreen.y - static_cast<int>(std::round(ry * nextH));

    SetWindowPos(hwnd_, nullptr, nextX, nextY, nextW, nextH, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PinWindow::applyOpacity(uint8_t alpha) {
    opacity_ = alpha;
    if (hwnd_) {
        SetLayeredWindowAttributes(hwnd_, 0, opacity_, LWA_ALPHA);
    }
}

void PinWindow::showHudToast(const std::wstring& text) {
    hudText_ = text;
    showHud_ = true;
    if (hwnd_) {
        SetTimer(hwnd_, kHudTimerId, 1000, nullptr);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void PinWindow::showContextMenu(int screenX, int screenY) {
    HMENU hMenu = CreatePopupMenu();
    HMENU hAlphaSub = CreatePopupMenu();
    if (!hMenu || !hAlphaSub) {
        if (hMenu) DestroyMenu(hMenu);
        if (hAlphaSub) DestroyMenu(hAlphaSub);
        return;
    }

    auto appendAlphaItem = [&](UINT id, const wchar_t* label, uint8_t targetAlpha) {
        const bool checked = std::abs(static_cast<int>(opacity_) - static_cast<int>(targetAlpha)) <= 8;
        AppendMenuW(hAlphaSub, MF_STRING | (checked ? MF_CHECKED : MF_UNCHECKED), id, label);
    };
    appendAlphaItem(IDM_PIN_ALPHA_100, L"100%", 255);
    appendAlphaItem(IDM_PIN_ALPHA_85, L"85%", 217);
    appendAlphaItem(IDM_PIN_ALPHA_70, L"70%", 179);
    appendAlphaItem(IDM_PIN_ALPHA_50, L"50%", 128);

    AppendMenuW(hMenu, MF_STRING, IDM_PIN_COPY, L"复制图片(Ctrl+C)");
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_SAVE, L"另存为(Ctrl+S)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_RESET_SIZE, L"重置大小(100%)");
    if (!AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hAlphaSub), L"透明度")) {
        DestroyMenu(hAlphaSub);
    }
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_CLOSE, L"关闭贴图(Esc)");

    SetForegroundWindow(hwnd_);
    ++modalDepth_;
    const UINT cmd = TrackPopupMenu(
        hMenu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON,
        screenX,
        screenY,
        0,
        hwnd_,
        nullptr);
    --modalDepth_;

    DestroyMenu(hMenu); // also destroys hAlphaSub

    if (pendingDestroy_ && modalDepth_ == 0) {
        auto cb = std::move(onClosed_);
        if (cb) cb(this);
        return;
    }

    switch (cmd) {
        case IDM_PIN_COPY:
            if (copyImageToClipboard(hwnd_, image_)) {
                showHudToast(L"已复制");
            }
            break;
        case IDM_PIN_SAVE: {
            ++modalDepth_;
            const bool saved = saveImageWithDialog(hwnd_, image_, lastSaveDir_);
            --modalDepth_;
            if (pendingDestroy_ && modalDepth_ == 0) {
                auto cb = std::move(onClosed_);
                if (cb) cb(this);
                return;
            }
            if (saved) {
                showHudToast(L"已保存");
            }
            break;
        }
        case IDM_PIN_RESET_SIZE: {
            RECT rc{};
            GetWindowRect(hwnd_, &rc);
            POINT center{(rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2};
            applyZoom(1.0f, center);
            showHudToast(L"100%");
            break;
        }
        case IDM_PIN_ALPHA_100:
            applyOpacity(255);
            showHudToast(L"透明度100%");
            break;
        case IDM_PIN_ALPHA_85:
            applyOpacity(217);
            showHudToast(L"透明度85%");
            break;
        case IDM_PIN_ALPHA_70:
            applyOpacity(179);
            showHudToast(L"透明度70%");
            break;
        case IDM_PIN_ALPHA_50:
            applyOpacity(128);
            showHudToast(L"透明度50%");
            break;
        case IDM_PIN_CLOSE:
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            break;
        default:
            break;
    }
}

void PinManager::createPin(HINSTANCE hInst, PixelBuffer image, PointI initialPos, std::wstring& lastSaveDir) {
    auto pin = std::make_unique<PinWindow>(hInst, std::move(image), initialPos, lastSaveDir);
    if (!pin->create([this](PinWindow* closedPin) {
            auto it = std::find_if(pins_.begin(), pins_.end(), [closedPin](const std::unique_ptr<PinWindow>& item) {
                return item.get() == closedPin;
            });
            if (it != pins_.end()) {
                pins_.erase(it);
            }
        })) {
        return;
    }
    pins_.push_back(std::move(pin));
}

void PinManager::closeAll() {
    auto toClose = std::move(pins_);
    pins_.clear();
    for (auto& pin : toClose) {
        if (pin) {
            pin->close();
        }
    }
}

} // namespace qs

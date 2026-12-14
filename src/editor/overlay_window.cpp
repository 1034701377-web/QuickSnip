#include "editor/overlay_window.h"
#include "common/gdi_utils.h"

#include <windowsx.h>
#include <commctrl.h>
#include <imm.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace qs {

namespace {

constexpr wchar_t kOverlayWndClass[] = L"QuickSnipOverlayWnd";
constexpr UINT_PTR kTextEditSubclassId = 1;
constexpr int kTextEditCtrlId = 1001;

std::unique_ptr<Gdiplus::FontFamily> createOverlayFontFamily() {
    auto fam = std::make_unique<Gdiplus::FontFamily>(L"Microsoft YaHei UI");
    if (fam->IsAvailable()) return fam;
    fam = std::make_unique<Gdiplus::FontFamily>(L"Microsoft YaHei");
    if (fam->IsAvailable()) return fam;
    return std::unique_ptr<Gdiplus::FontFamily>(Gdiplus::FontFamily::GenericSansSerif()->Clone());
}

bool hasNonWhitespace(const std::wstring& s) {
    for (wchar_t ch : s) {
        if (ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') {
            return true;
        }
    }
    return false;
}

std::wstring formatColorString(const ColorRGBA& c, bool hexFormat) {
    wchar_t buf[64]{};
    if (hexFormat) {
        std::swprintf(buf, std::size(buf), L"#%02X%02X%02X", c.r, c.g, c.b);
    } else {
        std::swprintf(buf, std::size(buf), L"RGB(%u,%u,%u)", c.r, c.g, c.b);
    }
    return buf;
}

} // namespace

OverlayWindow::OverlayWindow() = default;

OverlayWindow::~OverlayWindow() {
    close();
}

bool OverlayWindow::start(
    HINSTANCE hInst,
    HWND ownerHwnd,
    const AppSettings& settings,
    OverlayCallbacks callbacks) {
    close();

    hInst_ = hInst ? hInst : GetModuleHandleW(nullptr);
    ownerHwnd_ = ownerHwnd;
    settings_ = settings;
    callbacks_ = std::move(callbacks);

    annotations_.clear();
    toolbarState_ = ToolbarState{};
    phase_ = Phase::Hovering;
    hoverRect_ = {};
    selRect_ = {};
    dragStartSel_ = {};
    dragStartPt_ = {};
    activeHandle_ = ResizeHandle::None;
    currentAnn_ = {};
    showHexColor_ = true;
    mouseMovedOnce_ = false;
    imeComposing_ = false;
    reselectingFromEdit_ = false;
    priorEditSelRect_ = {};

    // Snapshot visible windows before opening the fullscreen overlay
    windowDetector_.captureWindowTree(ownerHwnd_);

    if (!captureVirtualScreen(snapshot_) || !snapshot_.pixels.valid()) {
        close();
        return false;
    }

    const int w = snapshot_.pixels.width;
    const int h = snapshot_.pixels.height;

    dimmedPixels_ = makeDimmedCopy(snapshot_.pixels, 0.52f);
    originalDib_ = createDibFromBuffer(snapshot_.pixels);
    dimmedDib_ = createDibFromBuffer(dimmedPixels_);
    backbufferDib_ = createEmptyDib(w, h);

    HDC screenDc = GetDC(nullptr);
    memDc_ = CreateCompatibleDC(screenDc);
    srcDc_ = CreateCompatibleDC(screenDc);
    ReleaseDC(nullptr, screenDc);

    if (!originalDib_ || !dimmedDib_ || !backbufferDib_ || !memDc_ || !srcDc_) {
        close();
        return false;
    }

    SelectObject(memDc_, backbufferDib_);

    POINT screenPt{};
    GetCursorPos(&screenPt);
    dpiScale_ = std::clamp(getDpiScaleForPoint(screenPt.x, screenPt.y), 1.0f, 3.5f);

    cursorPt_.x = std::clamp(static_cast<int>(screenPt.x) - snapshot_.virtualBounds.left, 0, w - 1);
    cursorPt_.y = std::clamp(static_cast<int>(screenPt.y) - snapshot_.virtualBounds.top, 0, h - 1);

    const RectI hitScreen = windowDetector_.hitTest(static_cast<int>(screenPt.x), static_cast<int>(screenPt.y), snapshot_.virtualBounds);
    hoverRect_ = clampRectToCanvas(RectI{
        hitScreen.left - snapshot_.virtualBounds.left,
        hitScreen.top - snapshot_.virtualBounds.top,
        hitScreen.right - snapshot_.virtualBounds.left,
        hitScreen.bottom - snapshot_.virtualBounds.top
    });

    renderToBackbuffer();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &OverlayWindow::wndProc;
    wc.hInstance = hInst_;
    wc.hCursor = nullptr;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kOverlayWndClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kOverlayWndClass,
        L"QuickSnipOverlay",
        WS_POPUP | WS_CLIPCHILDREN,
        snapshot_.virtualBounds.left,
        snapshot_.virtualBounds.top,
        w,
        h,
        ownerHwnd_,
        nullptr,
        hInst_,
        this);

    if (!hwnd_) {
        close();
        return false;
    }

    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    return true;
}

void OverlayWindow::releaseSessionResources() {
    imeComposing_ = false;
    reselectingFromEdit_ = false;
    priorEditSelRect_ = {};
    activeHandle_ = ResizeHandle::None;
    currentAnn_ = {};

    if (textEditFont_) {
        DeleteObject(textEditFont_);
        textEditFont_ = nullptr;
    }

    // Delete DCs before deleting DIB bitmaps so selected bitmaps are released cleanly
    if (memDc_) {
        DeleteDC(memDc_);
        memDc_ = nullptr;
    }
    if (srcDc_) {
        DeleteDC(srcDc_);
        srcDc_ = nullptr;
    }
    if (originalDib_) {
        DeleteObject(originalDib_);
        originalDib_ = nullptr;
    }
    if (dimmedDib_) {
        DeleteObject(dimmedDib_);
        dimmedDib_ = nullptr;
    }
    if (backbufferDib_) {
        DeleteObject(backbufferDib_);
        backbufferDib_ = nullptr;
    }

    snapshot_ = ScreenSnapshot{};
    dimmedPixels_ = PixelBuffer{};
    annotations_.clear();
}

void OverlayWindow::close() {
    if (textEditHwnd_) {
        HWND edit = textEditHwnd_;
        textEditHwnd_ = nullptr;
        imeComposing_ = false;
        if (IsWindow(edit)) {
            DestroyWindow(edit);
        }
    }

    if (hwnd_) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        if (GetCapture() == h) {
            ReleaseCapture();
        }
        if (IsWindow(h)) {
            DestroyWindow(h);
        }
    }

    releaseSessionResources();
}

void OverlayWindow::abortActiveDrag(bool releaseCaptureIfHeld) {
    bool changed = false;
    if (phase_ == Phase::Drawing) {
        annotations_.clearActive();
        currentAnn_ = Annotation{};
        phase_ = Phase::Editing;
        updateToolbarLayout();
        changed = true;
    } else if (phase_ == Phase::MovingSel || phase_ == Phase::ResizingSel) {
        if (!dragStartSel_.empty()) {
            selRect_ = dragStartSel_;
        }
        activeHandle_ = ResizeHandle::None;
        phase_ = Phase::Editing;
        updateToolbarLayout();
        changed = true;
    } else if (phase_ == Phase::Selecting) {
        if (reselectingFromEdit_ && !priorEditSelRect_.empty()) {
            selRect_ = priorEditSelRect_;
            reselectingFromEdit_ = false;
            priorEditSelRect_ = {};
            phase_ = Phase::Editing;
            updateToolbarLayout();
        } else {
            reselectingFromEdit_ = false;
            priorEditSelRect_ = {};
            selRect_ = {};
            phase_ = Phase::Hovering;
        }
        changed = true;
    }

    if (releaseCaptureIfHeld && hwnd_ && GetCapture() == hwnd_) {
        ReleaseCapture();
    }
    if (changed) {
        redraw();
    }
}

LRESULT CALLBACK OverlayWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    OverlayWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<OverlayWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) {
            self->hwnd_ = hwnd;
        }
    } else {
        self = reinterpret_cast<OverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (self && self->hwnd_ == hwnd) {
            self->hwnd_ = nullptr;
            self->textEditHwnd_ = nullptr;
            self->releaseSessionResources();
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    if (self) {
        return self->handleMessage(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK OverlayWindow::textEditSubclassProc(
    HWND hwnd,
    UINT msg,
    WPARAM wp,
    LPARAM lp,
    UINT_PTR uIdSubclass,
    DWORD_PTR dwRefData) {
    auto* self = reinterpret_cast<OverlayWindow*>(dwRefData);

    switch (msg) {
    case WM_NCDESTROY:
        if (self && self->textEditHwnd_ == hwnd) {
            self->textEditHwnd_ = nullptr;
            self->imeComposing_ = false;
        }
        RemoveWindowSubclass(hwnd, &OverlayWindow::textEditSubclassProc, uIdSubclass);
        break;

    case WM_IME_STARTCOMPOSITION:
        if (self) {
            self->imeComposing_ = true;
        }
        break;

    case WM_IME_ENDCOMPOSITION:
        if (self) {
            self->imeComposing_ = false;
        }
        break;

    case WM_KEYDOWN:
        if ((self && self->imeComposing_) || wp == VK_PROCESSKEY) {
            break;
        }
        if (wp == VK_ESCAPE) {
            if (self) {
                self->cancelTextInput();
                self->redraw();
            }
            return 0;
        }
        if (wp == VK_RETURN && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            if (self) {
                self->commitTextInput();
                self->redraw();
            }
            return 0;
        }
        break;

    case WM_CHAR:
        if (self && self->imeComposing_) {
            break;
        }
        // Suppress system beep on Esc (27) and Ctrl+Enter (10)
        if (wp == 27 || (wp == 10 && (GetKeyState(VK_CONTROL) & 0x8000) != 0)) {
            return 0;
        }
        break;

    default:
        break;
    }

    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT OverlayWindow::handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        paint(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SETCURSOR: {
        if (LOWORD(lp) != HTCLIENT) {
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        HCURSOR cur = LoadCursorW(nullptr, IDC_CROSS);
        if (phase_ == Phase::ResizingSel) {
            cur = cursorForHandle(activeHandle_);
        } else if (phase_ == Phase::MovingSel) {
            cur = LoadCursorW(nullptr, IDC_SIZEALL);
        } else if (phase_ == Phase::Editing) {
            if (toolbar_.contains(cursorPt_.x, cursorPt_.y)) {
                cur = LoadCursorW(nullptr, IDC_ARROW);
            } else {
                const ResizeHandle h = hitTestHandles(cursorPt_.x, cursorPt_.y);
                const bool allowHandle =
                    (toolbarState_.activeTool == ToolType::None) ||
                    !selRect_.contains(cursorPt_.x, cursorPt_.y);
                if (h != ResizeHandle::None && allowHandle) {
                    cur = cursorForHandle(h);
                } else if (toolbarState_.activeTool == ToolType::None) {
                    cur = selRect_.contains(cursorPt_.x, cursorPt_.y)
                        ? LoadCursorW(nullptr, IDC_SIZEALL)
                        : LoadCursorW(nullptr, IDC_CROSS);
                } else if (toolbarState_.activeTool == ToolType::Text) {
                    cur = selRect_.contains(cursorPt_.x, cursorPt_.y)
                        ? LoadCursorW(nullptr, IDC_IBEAM)
                        : LoadCursorW(nullptr, IDC_ARROW);
                } else {
                    cur = selRect_.contains(cursorPt_.x, cursorPt_.y)
                        ? LoadCursorW(nullptr, IDC_CROSS)
                        : LoadCursorW(nullptr, IDC_ARROW);
                }
            }
        }
        SetCursor(cur);
        return TRUE;
    }

    case WM_LBUTTONDOWN:
        onLeftButtonDown(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;

    case WM_MOUSEMOVE:
        onMouseMove(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;

    case WM_LBUTTONUP:
        onLeftButtonUp(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;

    case WM_LBUTTONDBLCLK:
        onLeftButtonDoubleClick(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;

    case WM_RBUTTONUP:
        onRightButtonUp(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;

    case WM_KEYDOWN:
        onKeyDown(wp);
        return 0;

    case WM_SYSKEYDOWN:
        if (wp == VK_F4) {
            cancelCapture();
            return 0;
        }
        break;

    case WM_COMMAND:
        if (LOWORD(wp) == kTextEditCtrlId && HIWORD(wp) == EN_CHANGE) {
            resizeTextEditToContent();
            return 0;
        }
        break;

    case WM_CTLCOLOREDIT:
        if (textEditHwnd_ && reinterpret_cast<HWND>(lp) == textEditHwnd_) {
            HDC hdc = reinterpret_cast<HDC>(wp);
            const ColorRGBA c = toolbarState_.activeColor;
            const int lum = (static_cast<int>(c.r) * 299 +
                             static_cast<int>(c.g) * 587 +
                             static_cast<int>(c.b) * 114) / 1000;
            static HBRUSH sLightBrush = CreateSolidBrush(RGB(255, 255, 255));
            static HBRUSH sDarkBrush = CreateSolidBrush(RGB(36, 38, 42));

            SetTextColor(hdc, RGB(c.r, c.g, c.b));
            if (lum > 205) {
                SetBkColor(hdc, RGB(36, 38, 42));
                return reinterpret_cast<LRESULT>(sDarkBrush);
            }
            SetBkColor(hdc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(sLightBrush);
        }
        break;

    case WM_CAPTURECHANGED:
        if (reinterpret_cast<HWND>(lp) != hwnd) {
            abortActiveDrag(false);
        }
        return 0;

    case WM_CANCELMODE:
        abortActiveDrag(true);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

void OverlayWindow::paint(HDC hdc) {
    if (!memDc_ || !snapshot_.pixels.valid()) return;
    BitBlt(
        hdc,
        0,
        0,
        snapshot_.pixels.width,
        snapshot_.pixels.height,
        memDc_,
        0,
        0,
        SRCCOPY);
}

void OverlayWindow::redraw() {
    if (!hwnd_) return;
    renderToBackbuffer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void OverlayWindow::renderToBackbuffer() {
    if (!memDc_ || !srcDc_ || !dimmedDib_ || !originalDib_ || !snapshot_.pixels.valid()) {
        return;
    }

    const int w = snapshot_.pixels.width;
    const int h = snapshot_.pixels.height;

    HGDIOBJ oldSrc = SelectObject(srcDc_, dimmedDib_);
    BitBlt(memDc_, 0, 0, w, h, srcDc_, 0, 0, SRCCOPY);

    const RectI activeRect = clampRectToCanvas(
        (phase_ == Phase::Hovering) ? hoverRect_ : selRect_);

    if (!activeRect.empty()) {
        SelectObject(srcDc_, originalDib_);
        BitBlt(
            memDc_,
            activeRect.left,
            activeRect.top,
            activeRect.width(),
            activeRect.height(),
            srcDc_,
            activeRect.left,
            activeRect.top,
            SRCCOPY);
    }
    SelectObject(srcDc_, oldSrc);

    Gdiplus::Graphics g(memDc_);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const bool previewingReselect =
        (phase_ == Phase::Selecting && reselectingFromEdit_ && dragStartSel_.width() > 0);
    if (phase_ != Phase::Hovering && !selRect_.empty() && !previewingReselect) {
        renderOverlayAnnotations(g, snapshot_.pixels, selRect_, annotations_);
    }

    drawSelectionChrome(g);
    drawDimensionBadge(g);

    if (phase_ == Phase::Hovering || phase_ == Phase::Selecting || phase_ == Phase::ResizingSel) {
        drawMagnifier(g);
    }

    if (phase_ == Phase::Editing && !selRect_.empty()) {
        toolbarState_.canUndo = annotations_.canUndo();
        toolbarState_.canRedo = annotations_.canRedo();
        toolbar_.render(g, toolbarState_, dpiScale_);
    }
}

void OverlayWindow::drawSelectionChrome(Gdiplus::Graphics& g) {
    const Gdiplus::Color accent = toGdiColor(settings_.accentColor);

    if (phase_ == Phase::Hovering) {
        if (!hoverRect_.empty()) {
            const float bw = std::max(2.0f, 2.4f * dpiScale_);
            Gdiplus::Pen pen(accent, bw);
            g.DrawRectangle(
                &pen,
                static_cast<float>(hoverRect_.left),
                static_cast<float>(hoverRect_.top),
                static_cast<float>(hoverRect_.width()),
                static_cast<float>(hoverRect_.height()));
        }
        return;
    }

    if (selRect_.empty()) return;

    const float borderW = std::max(1.2f, 1.5f * dpiScale_);
    Gdiplus::Pen borderPen(accent, borderW);
    g.DrawRectangle(
        &borderPen,
        static_cast<float>(selRect_.left),
        static_cast<float>(selRect_.top),
        static_cast<float>(selRect_.width()),
        static_cast<float>(selRect_.height()));

    // 8 white-filled green-bordered resize handles
    const float l = static_cast<float>(selRect_.left);
    const float t = static_cast<float>(selRect_.top);
    const float r = static_cast<float>(selRect_.right);
    const float b = static_cast<float>(selRect_.bottom);
    const float mx = (l + r) * 0.5f;
    const float my = (t + b) * 0.5f;

    const Gdiplus::PointF centers[8] = {
        {l, t}, {mx, t}, {r, t},
        {r, my}, {r, b}, {mx, b},
        {l, b}, {l, my}
    };

    const float halfSize = std::round(4.0f * dpiScale_);
    const float fullSize = halfSize * 2.0f;
    Gdiplus::SolidBrush whiteFill(Gdiplus::Color(255, 255, 255, 255));
    Gdiplus::Pen handleBorder(accent, std::max(1.2f, 1.4f * dpiScale_));

    for (const auto& pt : centers) {
        g.FillRectangle(&whiteFill, pt.X - halfSize, pt.Y - halfSize, fullSize, fullSize);
        g.DrawRectangle(&handleBorder, pt.X - halfSize, pt.Y - halfSize, fullSize, fullSize);
    }
}

void OverlayWindow::drawDimensionBadge(Gdiplus::Graphics& g) {
    const RectI target = (phase_ == Phase::Hovering) ? hoverRect_ : selRect_;
    if (target.empty()) return;

    const std::wstring label =
        std::to_wstring(target.width()) + L" × " + std::to_wstring(target.height());

    auto family = createOverlayFontFamily();
    Gdiplus::Font font(family.get(), 12.0f * dpiScale_, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat measureFmt(Gdiplus::StringFormat::GenericTypographic());
    Gdiplus::RectF measured;

    const Gdiplus::TextRenderingHint prevHint = g.GetTextRenderingHint();
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

    g.MeasureString(
        label.c_str(),
        static_cast<INT>(label.size()),
        &font,
        Gdiplus::PointF(0.0f, 0.0f),
        &measureFmt,
        &measured);

    const float pillW = measured.Width + 14.0f * dpiScale_;
    const float pillH = std::max(22.0f * dpiScale_, measured.Height + 7.0f * dpiScale_);
    const float margin = 6.0f * dpiScale_;

    float px = static_cast<float>(target.left);
    px = std::clamp(px, 4.0f * dpiScale_, std::max(4.0f * dpiScale_, snapshot_.pixels.width - pillW - 4.0f * dpiScale_));

    float py = static_cast<float>(target.top) - pillH - margin;
    if (py < 4.0f * dpiScale_) {
        py = static_cast<float>(target.top) + margin;
    }

    Gdiplus::GraphicsPath pillPath;
    addRoundedRectPath(pillPath, px, py, pillW, pillH, 4.0f * dpiScale_);
    Gdiplus::SolidBrush pillBg(Gdiplus::Color(216, 32, 33, 36));
    g.FillPath(&pillBg, &pillPath);

    Gdiplus::StringFormat centerFmt;
    centerFmt.SetAlignment(Gdiplus::StringAlignmentCenter);
    centerFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    Gdiplus::SolidBrush whiteBrush(Gdiplus::Color(255, 255, 255, 255));
    Gdiplus::RectF box(px, py + 0.5f * dpiScale_, pillW, pillH);
    g.DrawString(label.c_str(), static_cast<INT>(label.size()), &font, box, &centerFmt, &whiteBrush);

    g.SetTextRenderingHint(prevHint);
}

void OverlayWindow::drawMagnifier(Gdiplus::Graphics& g) {
    if (!snapshot_.pixels.valid()) return;

    constexpr int kCols = 13; // 10x pixel zoom across 13x11 neighborhood
    constexpr int kRows = 11;
    const int halfCols = kCols / 2;
    const int halfRows = kRows / 2;
    const int cellPx = std::max(8, static_cast<int>(std::lround(10.0f * dpiScale_)));

    const int gridW = kCols * cellPx;
    const int gridH = kRows * cellPx;
    const int footerH = static_cast<int>(std::lround(60.0f * dpiScale_));
    const int totalW = gridW;
    const int totalH = gridH + footerH;
    const int offset = static_cast<int>(std::lround(20.0f * dpiScale_));
    const int pad = static_cast<int>(std::lround(8.0f * dpiScale_));

    int lx = cursorPt_.x + offset;
    int ly = cursorPt_.y + offset + static_cast<int>(std::lround(4.0f * dpiScale_));
    if (lx + totalW > snapshot_.pixels.width - pad) {
        lx = cursorPt_.x - offset - totalW;
    }
    if (ly + totalH > snapshot_.pixels.height - pad) {
        ly = cursorPt_.y - offset - totalH;
    }
    lx = std::clamp(lx, pad, std::max(pad, snapshot_.pixels.width - totalW - pad));
    ly = std::clamp(ly, pad, std::max(pad, snapshot_.pixels.height - totalH - pad));

    const float radius = 7.0f * dpiScale_;

    // Drop shadow
    {
        Gdiplus::GraphicsPath sp;
        addRoundedRectPath(
            sp,
            static_cast<float>(lx) - 2.0f * dpiScale_,
            static_cast<float>(ly),
            static_cast<float>(totalW) + 4.0f * dpiScale_,
            static_cast<float>(totalH) + 4.0f * dpiScale_,
            radius + 2.0f * dpiScale_);
        Gdiplus::SolidBrush sb(Gdiplus::Color(48, 0, 0, 0));
        g.FillPath(&sb, &sp);
    }

    // Clip to rounded loupe container
    Gdiplus::GraphicsPath cardPath;
    addRoundedRectPath(
        cardPath,
        static_cast<float>(lx),
        static_cast<float>(ly),
        static_cast<float>(totalW),
        static_cast<float>(totalH),
        radius);

    const Gdiplus::GraphicsState saved = g.Save();
    g.SetClip(&cardPath);

    // Draw 10x magnified pixels
    const Gdiplus::SmoothingMode prevSmooth = g.GetSmoothingMode();
    g.SetSmoothingMode(Gdiplus::SmoothingModeNone);

    for (int ry = 0; ry < kRows; ++ry) {
        const int sy = cursorPt_.y + (ry - halfRows);
        for (int rx = 0; rx < kCols; ++rx) {
            const int sx = cursorPt_.x + (rx - halfCols);
            Gdiplus::Color pc(255, 24, 25, 28);
            if (sx >= 0 && sx < snapshot_.pixels.width && sy >= 0 && sy < snapshot_.pixels.height) {
                const ColorRGBA c = snapshot_.pixels.getPixel(sx, sy);
                pc = Gdiplus::Color(255, c.r, c.g, c.b);
            }
            Gdiplus::SolidBrush pb(pc);
            g.FillRectangle(&pb, lx + rx * cellPx, ly + ry * cellPx, cellPx, cellPx);
        }
    }

    // Subtle 1px pixel grid
    Gdiplus::Pen gridPen(Gdiplus::Color(28, 255, 255, 255), 1.0f);
    for (int rx = 1; rx < kCols; ++rx) {
        g.DrawLine(&gridPen, lx + rx * cellPx, ly, lx + rx * cellPx, ly + gridH);
    }
    for (int ry = 1; ry < kRows; ++ry) {
        g.DrawLine(&gridPen, lx, ly + ry * cellPx, lx + gridW, ly + ry * cellPx);
    }

    // Center crosshair bands & center pixel frame
    const Gdiplus::Color accent = toGdiColor(settings_.accentColor);
    Gdiplus::SolidBrush crossBand(Gdiplus::Color(58, accent.GetR(), accent.GetG(), accent.GetB()));
    g.FillRectangle(&crossBand, lx + halfCols * cellPx, ly, cellPx, gridH);
    g.FillRectangle(&crossBand, lx, ly + halfRows * cellPx, gridW, cellPx);

    Gdiplus::Pen centerBoxPen(Gdiplus::Color(245, 255, 255, 255), 1.5f);
    g.DrawRectangle(
        &centerBoxPen,
        lx + halfCols * cellPx,
        ly + halfRows * cellPx,
        cellPx,
        cellPx);

    g.SetSmoothingMode(prevSmooth);

    // Dark info footer
    Gdiplus::SolidBrush footerBg(Gdiplus::Color(244, 28, 30, 34));
    g.FillRectangle(&footerBg, lx, ly + gridH, totalW, footerH);

    const ColorRGBA centerColor = snapshot_.pixels.getPixel(cursorPt_.x, cursorPt_.y);
    const std::wstring colorText = formatColorString(centerColor, showHexColor_);

    const RectI dispRect = (phase_ == Phase::Hovering) ? hoverRect_ : selRect_;
    wchar_t coordBuf[64]{};
    std::swprintf(
        coordBuf,
        std::size(coordBuf),
        L"(%d,%d)  %d×%d",
        cursorPt_.x + snapshot_.virtualBounds.left,
        cursorPt_.y + snapshot_.virtualBounds.top,
        dispRect.width(),
        dispRect.height());

    auto family = createOverlayFontFamily();
    Gdiplus::Font mainFont(family.get(), 11.5f * dpiScale_, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font subFont(family.get(), 10.5f * dpiScale_, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::Font hintFont(family.get(), 9.5f * dpiScale_, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

    const float fx = static_cast<float>(lx) + 7.0f * dpiScale_;
    const float fy = static_cast<float>(ly + gridH) + 5.0f * dpiScale_;

    // Color swatch + HEX/RGB value
    const float sw = 12.0f * dpiScale_;
    Gdiplus::SolidBrush swatchFill(toGdiColor(centerColor));
    g.FillRectangle(&swatchFill, fx, fy + 1.5f * dpiScale_, sw, sw);
    Gdiplus::Pen swatchBorder(Gdiplus::Color(200, 255, 255, 255), 1.0f);
    g.DrawRectangle(&swatchBorder, fx, fy + 1.5f * dpiScale_, sw, sw);

    Gdiplus::SolidBrush whiteText(Gdiplus::Color(255, 255, 255, 255));
    Gdiplus::SolidBrush mutedText(Gdiplus::Color(255, 180, 186, 196));
    Gdiplus::StringFormat leftFmt(Gdiplus::StringFormat::GenericTypographic());

    g.DrawString(
        colorText.c_str(),
        static_cast<INT>(colorText.size()),
        &mainFont,
        Gdiplus::PointF(fx + sw + 6.0f * dpiScale_, fy),
        &leftFmt,
        &whiteText);

    const std::wstring coordStr(coordBuf);
    g.DrawString(
        coordStr.c_str(),
        static_cast<INT>(coordStr.size()),
        &subFont,
        Gdiplus::PointF(fx, fy + 18.0f * dpiScale_),
        &leftFmt,
        &mutedText);

    static const wchar_t kHint[] = L"按C复制色值 | Shift切换格式";
    g.DrawString(
        kHint,
        static_cast<INT>(std::wcslen(kHint)),
        &hintFont,
        Gdiplus::PointF(fx, fy + 35.5f * dpiScale_),
        &leftFmt,
        &mutedText);

    g.Restore(saved);

    // Crisp outer loupe border
    Gdiplus::Pen cardBorder(Gdiplus::Color(210, 255, 255, 255), 1.2f);
    g.DrawPath(&cardBorder, &cardPath);
}

void OverlayWindow::onLeftButtonDown(int x, int y) {
    if (!snapshot_.pixels.valid()) return;

    const int cx = std::clamp(x, 0, snapshot_.pixels.width - 1);
    const int cy = std::clamp(y, 0, snapshot_.pixels.height - 1);
    cursorPt_ = {cx, cy};

    // 1. Toolbar click takes highest priority in Editing phase
    if (phase_ == Phase::Editing && toolbar_.contains(cx, cy)) {
        ToolbarAction action = ToolbarAction::None;
        if (toolbar_.onClick(cx, cy, toolbarState_, action)) {
            if (action != ToolbarAction::None) {
                if (textEditHwnd_) {
                    commitTextInput();
                }
                handleToolbarAction(action);
            } else {
                // Sub-bar option updated: live-refresh inline text editor if active
                if (textEditHwnd_) {
                    HFONT newFont = CreateFontW(
                        -toolbarState_.fontSizePx(),
                        0, 0, 0,
                        FW_NORMAL,
                        FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET,
                        OUT_TT_PRECIS,
                        CLIP_DEFAULT_PRECIS,
                        CLEARTYPE_QUALITY,
                        DEFAULT_PITCH | FF_DONTCARE,
                        L"Microsoft YaHei UI");
                    if (newFont) {
                        SendMessageW(textEditHwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(newFont), TRUE);
                        if (textEditFont_) {
                            DeleteObject(textEditFont_);
                        }
                        textEditFont_ = newFont;
                    }
                    resizeTextEditToContent();
                    InvalidateRect(textEditHwnd_, nullptr, TRUE);
                    SetFocus(textEditHwnd_);
                }
                redraw();
            }
            return;
        }
    }

    // 2. Clicking outside an active inline text edit commits the text
    if (textEditHwnd_) {
        commitTextInput();
        redraw();
        return;
    }

    if (phase_ == Phase::Hovering) {
        SetCapture(hwnd_);
        reselectingFromEdit_ = false;
        priorEditSelRect_ = {};
        phase_ = Phase::Selecting;
        dragStartPt_ = {cx, cy};
        dragStartSel_ = {cx, cy, cx, cy}; // width() == 0 denotes drag threshold (<4px) not yet crossed
        selRect_ = hoverRect_;
        redraw();
        return;
    }

    if (phase_ == Phase::Editing) {
        // Check resize handles
        const ResizeHandle handle = hitTestHandles(cx, cy);
        const bool allowResize =
            (toolbarState_.activeTool == ToolType::None) ||
            !selRect_.contains(cx, cy);
        if (handle != ResizeHandle::None && allowResize) {
            SetCapture(hwnd_);
            phase_ = Phase::ResizingSel;
            activeHandle_ = handle;
            dragStartPt_ = {cx, cy};
            dragStartSel_ = selRect_;
            return;
        }

        if (toolbarState_.activeTool == ToolType::None) {
            if (selRect_.contains(cx, cy)) {
                SetCapture(hwnd_);
                phase_ = Phase::MovingSel;
                dragStartPt_ = {cx, cy};
                dragStartSel_ = selRect_;
            } else {
                // Defer clearing existing annotations until a new >=4px drag actually commits
                SetCapture(hwnd_);
                reselectingFromEdit_ = true;
                priorEditSelRect_ = selRect_;
                phase_ = Phase::Selecting;
                dragStartPt_ = {cx, cy};
                dragStartSel_ = {cx, cy, cx, cy};
            }
            return;
        }

        // Drawing tool active inside selection
        if (selRect_.contains(cx, cy)) {
            if (toolbarState_.activeTool == ToolType::StepNumber) {
                Annotation step{};
                step.type = ToolType::StepNumber;
                step.color = toolbarState_.activeColor;
                step.thickness = toolbarState_.strokeWidthPx();
                step.stepNumber = annotations_.nextStepNumber();
                step.start = {cx, cy};
                step.end = {cx, cy};
                annotations_.push(std::move(step));
                updateToolbarLayout();
                redraw();
                return;
            }

            if (toolbarState_.activeTool == ToolType::Text) {
                beginTextInput(cx, cy);
                return;
            }

            SetCapture(hwnd_);
            phase_ = Phase::Drawing;
            currentAnn_ = Annotation{};
            currentAnn_.type = toolbarState_.activeTool;
            currentAnn_.color = toolbarState_.activeColor;
            currentAnn_.thickness = (toolbarState_.activeTool == ToolType::Mosaic)
                ? toolbarState_.mosaicBrushRadius()
                : toolbarState_.strokeWidthPx();
            currentAnn_.fontSize = toolbarState_.fontSizePx();
            currentAnn_.mosaicMode = toolbarState_.mosaicMode;
            currentAnn_.start = {cx, cy};
            currentAnn_.end = {cx, cy};
            if (currentAnn_.type == ToolType::Brush ||
                currentAnn_.type == ToolType::Highlighter ||
                currentAnn_.type == ToolType::Mosaic) {
                currentAnn_.points.push_back({cx, cy});
            }
            annotations_.setActive(&currentAnn_);
            redraw();
        }
    }
}

void OverlayWindow::onMouseMove(int x, int y) {
    if (!snapshot_.pixels.valid()) return;

    const int w = snapshot_.pixels.width;
    const int h = snapshot_.pixels.height;
    const int cx = std::clamp(x, 0, w - 1);
    const int cy = std::clamp(y, 0, h - 1);
    cursorPt_ = {cx, cy};
    mouseMovedOnce_ = true;

    switch (phase_) {
    case Phase::Hovering: {
        const int sx = cx + snapshot_.virtualBounds.left;
        const int sy = cy + snapshot_.virtualBounds.top;
        const RectI hit = windowDetector_.hitTest(sx, sy, snapshot_.virtualBounds);
        hoverRect_ = clampRectToCanvas(RectI{
            hit.left - snapshot_.virtualBounds.left,
            hit.top - snapshot_.virtualBounds.top,
            hit.right - snapshot_.virtualBounds.left,
            hit.bottom - snapshot_.virtualBounds.top
        });
        redraw();
        break;
    }

    case Phase::Selecting: {
        if (dragStartSel_.width() == 0) {
            if (std::abs(cx - dragStartPt_.x) >= 4 || std::abs(cy - dragStartPt_.y) >= 4) {
                dragStartSel_.right = dragStartSel_.left + 1;
            }
        }
        if (dragStartSel_.width() > 0) {
            selRect_ = clampRectToCanvas(RectI::normalized(dragStartPt_.x, dragStartPt_.y, cx, cy));
        }
        redraw();
        break;
    }

    case Phase::MovingSel: {
        int dx = cx - dragStartPt_.x;
        int dy = cy - dragStartPt_.y;
        dx = std::clamp(dx, -dragStartSel_.left, w - dragStartSel_.right);
        dy = std::clamp(dy, -dragStartSel_.top, h - dragStartSel_.bottom);
        selRect_ = RectI{
            dragStartSel_.left + dx,
            dragStartSel_.top + dy,
            dragStartSel_.right + dx,
            dragStartSel_.bottom + dy
        };
        updateToolbarLayout();
        redraw();
        break;
    }

    case Phase::ResizingSel: {
        int x1 = dragStartSel_.left;
        int y1 = dragStartSel_.top;
        int x2 = dragStartSel_.right;
        int y2 = dragStartSel_.bottom;

        switch (activeHandle_) {
        case ResizeHandle::TopLeft:     x1 = cx; y1 = cy; break;
        case ResizeHandle::Top:         y1 = cy; break;
        case ResizeHandle::TopRight:    x2 = cx; y1 = cy; break;
        case ResizeHandle::Right:       x2 = cx; break;
        case ResizeHandle::BottomRight: x2 = cx; y2 = cy; break;
        case ResizeHandle::Bottom:      y2 = cy; break;
        case ResizeHandle::BottomLeft:  x1 = cx; y2 = cy; break;
        case ResizeHandle::Left:        x1 = cx; break;
        default: break;
        }

        RectI nr = clampRectToCanvas(RectI::normalized(x1, y1, x2, y2));
        if (nr.width() < 1) {
            if (nr.right < w) nr.right = nr.left + 1;
            else nr.left = std::max(0, nr.right - 1);
        }
        if (nr.height() < 1) {
            if (nr.bottom < h) nr.bottom = nr.top + 1;
            else nr.top = std::max(0, nr.bottom - 1);
        }
        selRect_ = nr;
        updateToolbarLayout();
        redraw();
        break;
    }

    case Phase::Drawing: {
        if (currentAnn_.end.x == cx && currentAnn_.end.y == cy) {
            break;
        }
        currentAnn_.end = {cx, cy};
        if (currentAnn_.type == ToolType::Brush ||
            currentAnn_.type == ToolType::Highlighter ||
            currentAnn_.type == ToolType::Mosaic) {
            if (currentAnn_.points.empty() ||
                currentAnn_.points.back().x != cx ||
                currentAnn_.points.back().y != cy) {
                currentAnn_.points.push_back({cx, cy});
            }
        }
        annotations_.setActive(&currentAnn_);
        redraw();
        break;
    }

    case Phase::Editing: {
        if (toolbar_.onMouseMove(cx, cy)) {
            redraw();
        }
        break;
    }
    }
}

void OverlayWindow::onLeftButtonUp(int x, int y) {
    if (!snapshot_.pixels.valid()) {
        if (hwnd_ && GetCapture() == hwnd_) {
            ReleaseCapture();
        }
        return;
    }

    const int cx = std::clamp(x, 0, snapshot_.pixels.width - 1);
    const int cy = std::clamp(y, 0, snapshot_.pixels.height - 1);
    cursorPt_ = {cx, cy};

    if (phase_ == Phase::Selecting) {
        RectI candidate{};
        if (dragStartSel_.width() > 0) {
            candidate = clampRectToCanvas(RectI::normalized(dragStartPt_.x, dragStartPt_.y, cx, cy));
        }
        const bool validDrag = (dragStartSel_.width() > 0 && candidate.width() >= 4 && candidate.height() >= 4);
        if (validDrag) {
            selRect_ = candidate;
            if (reselectingFromEdit_) {
                annotations_.clear();
            }
        } else if (reselectingFromEdit_ && !priorEditSelRect_.empty()) {
            selRect_ = priorEditSelRect_;
        } else {
            selRect_ = !hoverRect_.empty()
                ? hoverRect_
                : RectI{0, 0, snapshot_.pixels.width, snapshot_.pixels.height};
        }
        reselectingFromEdit_ = false;
        priorEditSelRect_ = {};
        phase_ = Phase::Editing;
        if (hwnd_ && GetCapture() == hwnd_) {
            ReleaseCapture();
        }
        updateToolbarLayout();
        redraw();
        return;
    }

    if (phase_ == Phase::MovingSel || phase_ == Phase::ResizingSel) {
        activeHandle_ = ResizeHandle::None;
        phase_ = Phase::Editing;
        if (hwnd_ && GetCapture() == hwnd_) {
            ReleaseCapture();
        }
        updateToolbarLayout();
        redraw();
        return;
    }

    if (phase_ == Phase::Drawing) {
        currentAnn_.end = {cx, cy};
        if (currentAnn_.type == ToolType::Brush ||
            currentAnn_.type == ToolType::Highlighter ||
            currentAnn_.type == ToolType::Mosaic) {
            if (currentAnn_.points.empty() ||
                currentAnn_.points.back().x != cx ||
                currentAnn_.points.back().y != cy) {
                currentAnn_.points.push_back({cx, cy});
            }
        }
        annotations_.clearActive();

        bool shouldPush = true;
        if (currentAnn_.type == ToolType::Rect || currentAnn_.type == ToolType::Ellipse) {
            shouldPush = (std::abs(currentAnn_.end.x - currentAnn_.start.x) >= 2 ||
                          std::abs(currentAnn_.end.y - currentAnn_.start.y) >= 2);
        } else if (currentAnn_.type == ToolType::Arrow) {
            const double dist = std::hypot(
                static_cast<double>(currentAnn_.end.x - currentAnn_.start.x),
                static_cast<double>(currentAnn_.end.y - currentAnn_.start.y));
            shouldPush = (dist >= 3.0);
        }

        if (shouldPush) {
            annotations_.push(std::move(currentAnn_));
        }
        currentAnn_ = Annotation{};
        phase_ = Phase::Editing;
        if (hwnd_ && GetCapture() == hwnd_) {
            ReleaseCapture();
        }
        updateToolbarLayout();
        redraw();
        return;
    }

    if (hwnd_ && GetCapture() == hwnd_) {
        ReleaseCapture();
    }
}

void OverlayWindow::onLeftButtonDoubleClick(int x, int y) {
    if (phase_ == Phase::Editing &&
        toolbarState_.activeTool == ToolType::None &&
        !toolbar_.contains(x, y) &&
        selRect_.contains(x, y)) {
        finishCopy();
    }
}

void OverlayWindow::onRightButtonUp(int x, int y) {
    (void)x;
    (void)y;

    if (textEditHwnd_) {
        cancelTextInput();
        redraw();
        return;
    }

    if (phase_ == Phase::Drawing) {
        annotations_.clearActive();
        currentAnn_ = Annotation{};
        phase_ = Phase::Editing;
        if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
        redraw();
        return;
    }

    if (phase_ == Phase::Editing ||
        phase_ == Phase::Selecting ||
        phase_ == Phase::MovingSel ||
        phase_ == Phase::ResizingSel) {
        annotations_.clear();
        toolbarState_.activeTool = ToolType::None;
        activeHandle_ = ResizeHandle::None;
        reselectingFromEdit_ = false;
        priorEditSelRect_ = {};
        selRect_ = {};
        phase_ = Phase::Hovering;
        if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();

        if (snapshot_.pixels.valid()) {
            const int sx = cursorPt_.x + snapshot_.virtualBounds.left;
            const int sy = cursorPt_.y + snapshot_.virtualBounds.top;
            const RectI hit = windowDetector_.hitTest(sx, sy, snapshot_.virtualBounds);
            hoverRect_ = clampRectToCanvas(RectI{
                hit.left - snapshot_.virtualBounds.left,
                hit.top - snapshot_.virtualBounds.top,
                hit.right - snapshot_.virtualBounds.left,
                hit.bottom - snapshot_.virtualBounds.top
            });
        }
        redraw();
        return;
    }

    cancelCapture();
}

void OverlayWindow::onKeyDown(WPARAM vk) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    if (vk == VK_SHIFT) {
        if (phase_ == Phase::Hovering || phase_ == Phase::Selecting) {
            showHexColor_ = !showHexColor_;
            redraw();
        }
        return;
    }

    if (vk == 'C' && !ctrl && (phase_ == Phase::Hovering || phase_ == Phase::Selecting)) {
        if (snapshot_.pixels.valid()) {
            const ColorRGBA c = snapshot_.pixels.getPixel(cursorPt_.x, cursorPt_.y);
            const std::wstring colorText = formatColorString(c, showHexColor_);
            auto cb = callbacks_.onCopyColor;
            close();
            if (cb) cb(colorText);
        }
        return;
    }

    if (vk == VK_ESCAPE) {
        if (textEditHwnd_) {
            cancelTextInput();
            redraw();
            return;
        }
        if (phase_ == Phase::Drawing) {
            annotations_.clearActive();
            currentAnn_ = Annotation{};
            phase_ = Phase::Editing;
            if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
            redraw();
            return;
        }
        if (phase_ == Phase::Editing && toolbarState_.activeTool != ToolType::None) {
            toolbarState_.activeTool = ToolType::None;
            updateToolbarLayout();
            redraw();
            return;
        }
        cancelCapture();
        return;
    }

    if (vk == VK_RETURN && !textEditHwnd_) {
        if (phase_ == Phase::Hovering && !hoverRect_.empty()) {
            selRect_ = hoverRect_;
            finishCopy();
        } else if (phase_ == Phase::Editing && !selRect_.empty()) {
            finishCopy();
        }
        return;
    }

    if (ctrl && vk == 'Z' && !textEditHwnd_) {
        if (phase_ == Phase::Editing && annotations_.canUndo()) {
            annotations_.undo();
            updateToolbarLayout();
            redraw();
        }
        return;
    }

    if (ctrl && vk == 'Y' && !textEditHwnd_) {
        if (phase_ == Phase::Editing && annotations_.canRedo()) {
            annotations_.redo();
            updateToolbarLayout();
            redraw();
        }
        return;
    }

    if (ctrl && vk == 'S') {
        if (textEditHwnd_) {
            commitTextInput();
        }
        if (phase_ == Phase::Editing && !selRect_.empty()) {
            finishSave();
        }
        return;
    }

    if (ctrl && vk == 'C' && !textEditHwnd_) {
        if (phase_ == Phase::Editing && !selRect_.empty()) {
            finishCopy();
        }
        return;
    }

    if (!textEditHwnd_ &&
        (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN) &&
        snapshot_.pixels.valid()) {
        const int dx = (vk == VK_LEFT) ? -1 : ((vk == VK_RIGHT) ? 1 : 0);
        const int dy = (vk == VK_UP) ? -1 : ((vk == VK_DOWN) ? 1 : 0);
        const int w = snapshot_.pixels.width;
        const int h = snapshot_.pixels.height;

        if (phase_ == Phase::Hovering || phase_ == Phase::Selecting) {
            POINT pt{};
            if (GetCursorPos(&pt)) {
                SetCursorPos(pt.x + dx, pt.y + dy);
            }
            return;
        }

        if (phase_ == Phase::Editing && !selRect_.empty()) {
            if (shift) {
                selRect_.right = std::clamp(selRect_.right + dx, selRect_.left + 1, w);
                selRect_.bottom = std::clamp(selRect_.bottom + dy, selRect_.top + 1, h);
            } else {
                const int adx = std::clamp(dx, -selRect_.left, w - selRect_.right);
                const int ady = std::clamp(dy, -selRect_.top, h - selRect_.bottom);
                selRect_.left += adx;
                selRect_.right += adx;
                selRect_.top += ady;
                selRect_.bottom += ady;
            }
            updateToolbarLayout();
            redraw();
        }
    }
}

void OverlayWindow::handleToolbarAction(ToolbarAction action) {
    auto toggleTool = [&](ToolType t) {
        toolbarState_.activeTool = (toolbarState_.activeTool == t) ? ToolType::None : t;
        updateToolbarLayout();
        redraw();
    };

    switch (action) {
    case ToolbarAction::ToolRect:        toggleTool(ToolType::Rect); break;
    case ToolbarAction::ToolEllipse:     toggleTool(ToolType::Ellipse); break;
    case ToolbarAction::ToolArrow:       toggleTool(ToolType::Arrow); break;
    case ToolbarAction::ToolBrush:       toggleTool(ToolType::Brush); break;
    case ToolbarAction::ToolHighlighter: toggleTool(ToolType::Highlighter); break;
    case ToolbarAction::ToolMosaic:      toggleTool(ToolType::Mosaic); break;
    case ToolbarAction::ToolText:        toggleTool(ToolType::Text); break;
    case ToolbarAction::ToolStepNumber:  toggleTool(ToolType::StepNumber); break;

    case ToolbarAction::Undo:
        if (annotations_.canUndo()) {
            annotations_.undo();
            updateToolbarLayout();
            redraw();
        }
        break;

    case ToolbarAction::Redo:
        if (annotations_.canRedo()) {
            annotations_.redo();
            updateToolbarLayout();
            redraw();
        }
        break;

    case ToolbarAction::ScrollCapture:
        finishScrollCapture();
        break;

    case ToolbarAction::Ocr:
        finishOcr();
        break;

    case ToolbarAction::Pin:
        finishPin();
        break;

    case ToolbarAction::Save:
        finishSave();
        break;

    case ToolbarAction::Cancel:
        cancelCapture();
        break;

    case ToolbarAction::Done:
        finishCopy();
        break;

    default:
        break;
    }
}

void OverlayWindow::finishCopy() {
    if (textEditHwnd_) commitTextInput();
    if (selRect_.empty() || !snapshot_.pixels.valid()) return;

    PixelBuffer finalImg = renderFinalAnnotatedImage(snapshot_.pixels, selRect_, annotations_);
    auto cb = callbacks_.onCopy;
    close();
    if (cb && finalImg.valid()) {
        cb(finalImg);
    }
}

void OverlayWindow::finishSave() {
    if (textEditHwnd_) commitTextInput();
    if (selRect_.empty() || !snapshot_.pixels.valid()) return;

    PixelBuffer finalImg = renderFinalAnnotatedImage(snapshot_.pixels, selRect_, annotations_);
    auto cb = callbacks_.onSave;
    close();
    if (cb && finalImg.valid()) {
        cb(finalImg);
    }
}

void OverlayWindow::finishPin() {
    if (textEditHwnd_) commitTextInput();
    if (selRect_.empty() || !snapshot_.pixels.valid()) return;

    PixelBuffer finalImg = renderFinalAnnotatedImage(snapshot_.pixels, selRect_, annotations_);
    auto cb = callbacks_.onPin;
    close();
    if (cb && finalImg.valid()) {
        cb(finalImg);
    }
}

void OverlayWindow::finishOcr() {
    if (textEditHwnd_) commitTextInput();
    if (selRect_.empty() || !snapshot_.pixels.valid()) return;

    PixelBuffer finalImg = renderFinalAnnotatedImage(snapshot_.pixels, selRect_, annotations_);
    auto cb = callbacks_.onOcr;
    close();
    if (cb && finalImg.valid()) {
        cb(finalImg);
    }
}

void OverlayWindow::finishScrollCapture() {
    if (textEditHwnd_) commitTextInput();
    if (selRect_.empty() || !snapshot_.pixels.valid()) return;

    const RectI screenRect{
        selRect_.left + snapshot_.virtualBounds.left,
        selRect_.top + snapshot_.virtualBounds.top,
        selRect_.right + snapshot_.virtualBounds.left,
        selRect_.bottom + snapshot_.virtualBounds.top
    };
    auto cb = callbacks_.onStartScrollCapture;
    close();
    if (cb) {
        cb(screenRect);
    }
}

void OverlayWindow::cancelCapture() {
    if (textEditHwnd_) cancelTextInput();
    auto cb = callbacks_.onCancel;
    close();
    if (cb) {
        cb();
    }
}

void OverlayWindow::beginTextInput(int x, int y) {
    if (textEditHwnd_) {
        commitTextInput();
    }
    if (!hwnd_ || selRect_.empty()) return;

    const int fontPx = toolbarState_.fontSizePx();
    const int initW = std::min(
        std::max(120, static_cast<int>(150.0f * dpiScale_)),
        std::max(60, selRect_.right - x));
    const int initH = fontPx + 14;

    const int ax = std::clamp(x, selRect_.left, std::max(selRect_.left, selRect_.right - 24));
    const int ay = std::clamp(y, selRect_.top, std::max(selRect_.top, selRect_.bottom - initH));
    textAnchor_ = {ax, ay};

    if (textEditFont_) {
        DeleteObject(textEditFont_);
        textEditFont_ = nullptr;
    }
    textEditFont_ = CreateFontW(
        -fontPx,
        0, 0, 0,
        FW_NORMAL,
        FALSE, FALSE, FALSE,
        DEFAULT_CHARSET,
        OUT_TT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        L"Microsoft YaHei UI");

    imeComposing_ = false;
    textEditHwnd_ = CreateWindowExW(
        0,
        L"EDIT",
        L"",
        WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_WANTRETURN,
        ax,
        ay,
        initW,
        initH,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kTextEditCtrlId)),
        hInst_,
        nullptr);

    if (!textEditHwnd_) return;

    if (textEditFont_) {
        SendMessageW(textEditHwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(textEditFont_), TRUE);
    }
    SendMessageW(textEditHwnd_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(4, 4));

    SetWindowSubclass(
        textEditHwnd_,
        &OverlayWindow::textEditSubclassProc,
        kTextEditSubclassId,
        reinterpret_cast<DWORD_PTR>(this));

    resizeTextEditToContent();
    SetFocus(textEditHwnd_);
}

void OverlayWindow::commitTextInput() {
    if (!textEditHwnd_) return;

    HWND edit = textEditHwnd_;
    if (IsWindow(edit)) {
        if (HIMC himc = ImmGetContext(edit)) {
            if (imeComposing_ || ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0) > 0) {
                ImmNotifyIME(himc, NI_COMPOSITIONSTR, CPS_COMPLETE, 0);
            }
            ImmReleaseContext(edit, himc);
        }
    }
    imeComposing_ = false;
    textEditHwnd_ = nullptr;

    std::wstring content;
    if (IsWindow(edit)) {
        const int len = GetWindowTextLengthW(edit);
        if (len > 0) {
            content.resize(static_cast<size_t>(len) + 1, L'\0');
            const int copied = GetWindowTextW(edit, content.data(), len + 1);
            content.resize(copied > 0 ? static_cast<size_t>(copied) : 0);
        }
        DestroyWindow(edit);
    }
    if (textEditFont_) {
        DeleteObject(textEditFont_);
        textEditFont_ = nullptr;
    }
    if (hwnd_ && IsWindow(hwnd_)) {
        SetFocus(hwnd_);
    }

    if (hasNonWhitespace(content)) {
        Annotation ann{};
        ann.type = ToolType::Text;
        ann.color = toolbarState_.activeColor;
        ann.fontSize = toolbarState_.fontSizePx();
        ann.start = {textAnchor_.x + 4, textAnchor_.y + 2};
        ann.end = ann.start;
        ann.text = std::move(content);
        annotations_.push(std::move(ann));
        updateToolbarLayout();
    }
}

void OverlayWindow::cancelTextInput() {
    if (textEditHwnd_) {
        HWND edit = textEditHwnd_;
        textEditHwnd_ = nullptr;
        if (IsWindow(edit)) {
            if (HIMC himc = ImmGetContext(edit)) {
                if (imeComposing_ || ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0) > 0) {
                    ImmNotifyIME(himc, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
                }
                ImmReleaseContext(edit, himc);
            }
            DestroyWindow(edit);
        }
    }
    imeComposing_ = false;
    if (textEditFont_) {
        DeleteObject(textEditFont_);
        textEditFont_ = nullptr;
    }
    if (hwnd_ && IsWindow(hwnd_)) {
        SetFocus(hwnd_);
    }
}

void OverlayWindow::resizeTextEditToContent() {
    if (!textEditHwnd_ || !snapshot_.pixels.valid()) return;

    std::wstring text;
    const int len = GetWindowTextLengthW(textEditHwnd_);
    if (len > 0) {
        text.resize(static_cast<size_t>(len) + 1, L'\0');
        const int copied = GetWindowTextW(textEditHwnd_, text.data(), len + 1);
        text.resize(copied > 0 ? static_cast<size_t>(copied) : 0);
    }

    HDC hdc = GetDC(textEditHwnd_);
    HGDIOBJ oldFont = textEditFont_ ? SelectObject(hdc, textEditFont_) : nullptr;

    TEXTMETRICW tm{};
    GetTextMetricsW(hdc, &tm);
    const int lineH = std::max(toolbarState_.fontSizePx() + 4, static_cast<int>(tm.tmHeight + tm.tmExternalLeading));

    int maxLineW = 0;
    int lineCount = 1;
    size_t lineStart = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == L'\n') {
            size_t segEnd = i;
            if (segEnd > lineStart && text[segEnd - 1] == L'\r') {
                --segEnd;
            }
            const int segLen = static_cast<int>(segEnd - lineStart);
            if (segLen > 0) {
                SIZE sz{};
                GetTextExtentPoint32W(hdc, text.data() + lineStart, segLen, &sz);
                maxLineW = std::max(maxLineW, static_cast<int>(sz.cx));
            }
            if (i < text.size()) {
                ++lineCount;
            }
            lineStart = i + 1;
        }
    }

    if (oldFont) SelectObject(hdc, oldFont);
    ReleaseDC(textEditHwnd_, hdc);

    const int minW = std::max(100, static_cast<int>(130.0f * dpiScale_));
    const int maxW = std::max(60, std::min(selRect_.right, snapshot_.pixels.width) - textAnchor_.x);
    const int maxH = std::max(lineH + 10, std::min(selRect_.bottom, snapshot_.pixels.height) - textAnchor_.y);

    const int desiredW = std::clamp(maxLineW + 28, std::min(minW, maxW), maxW);
    const int desiredH = std::clamp(lineCount * lineH + 12, lineH + 10, maxH);

    SetWindowPos(
        textEditHwnd_,
        nullptr,
        textAnchor_.x,
        textAnchor_.y,
        desiredW,
        desiredH,
        SWP_NOZORDER | SWP_NOACTIVATE);
}

OverlayWindow::ResizeHandle OverlayWindow::hitTestHandles(int x, int y) const {
    if (selRect_.empty()) return ResizeHandle::None;

    const int tol = std::max(6, static_cast<int>(std::lround(7.0f * dpiScale_)));
    const int l = selRect_.left;
    const int t = selRect_.top;
    const int r = selRect_.right;
    const int b = selRect_.bottom;
    const int mx = (l + r) / 2;
    const int my = (t + b) / 2;

    auto nearPt = [tol](int px, int py, int hx, int hy) {
        return std::abs(px - hx) <= tol && std::abs(py - hy) <= tol;
    };

    if (nearPt(x, y, l, t))  return ResizeHandle::TopLeft;
    if (nearPt(x, y, r, t))  return ResizeHandle::TopRight;
    if (nearPt(x, y, r, b))  return ResizeHandle::BottomRight;
    if (nearPt(x, y, l, b))  return ResizeHandle::BottomLeft;
    if (nearPt(x, y, mx, t)) return ResizeHandle::Top;
    if (nearPt(x, y, r, my)) return ResizeHandle::Right;
    if (nearPt(x, y, mx, b)) return ResizeHandle::Bottom;
    if (nearPt(x, y, l, my)) return ResizeHandle::Left;

    // Also allow grabbing edges directly when no drawing tool is active
    if (toolbarState_.activeTool == ToolType::None) {
        const int edgeTol = std::max(4, static_cast<int>(std::lround(5.0f * dpiScale_)));
        if (x >= l && x <= r && std::abs(y - t) <= edgeTol) return ResizeHandle::Top;
        if (x >= l && x <= r && std::abs(y - b) <= edgeTol) return ResizeHandle::Bottom;
        if (y >= t && y <= b && std::abs(x - l) <= edgeTol) return ResizeHandle::Left;
        if (y >= t && y <= b && std::abs(x - r) <= edgeTol) return ResizeHandle::Right;
    }

    return ResizeHandle::None;
}

HCURSOR OverlayWindow::cursorForHandle(ResizeHandle h) const {
    switch (h) {
    case ResizeHandle::TopLeft:
    case ResizeHandle::BottomRight:
        return LoadCursorW(nullptr, IDC_SIZENWSE);
    case ResizeHandle::TopRight:
    case ResizeHandle::BottomLeft:
        return LoadCursorW(nullptr, IDC_SIZENESW);
    case ResizeHandle::Top:
    case ResizeHandle::Bottom:
        return LoadCursorW(nullptr, IDC_SIZENS);
    case ResizeHandle::Left:
    case ResizeHandle::Right:
        return LoadCursorW(nullptr, IDC_SIZEWE);
    default:
        return LoadCursorW(nullptr, IDC_ARROW);
    }
}

RectI OverlayWindow::clampRectToCanvas(const RectI& r) const {
    if (!snapshot_.pixels.valid()) return {};
    const int w = snapshot_.pixels.width;
    const int h = snapshot_.pixels.height;
    RectI out;
    out.left = std::clamp(r.left, 0, w);
    out.top = std::clamp(r.top, 0, h);
    out.right = std::clamp(r.right, out.left, w);
    out.bottom = std::clamp(r.bottom, out.top, h);
    return out;
}

void OverlayWindow::updateToolbarLayout() {
    if (!snapshot_.pixels.valid() || selRect_.empty()) return;
    toolbarState_.canUndo = annotations_.canUndo();
    toolbarState_.canRedo = annotations_.canRedo();
    const RectI canvasBounds{0, 0, snapshot_.pixels.width, snapshot_.pixels.height};
    toolbar_.layout(selRect_, canvasBounds, toolbarState_, dpiScale_);
}

} // namespace qs

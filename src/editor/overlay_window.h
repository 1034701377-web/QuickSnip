#pragma once

#include "common/types.h"
#include "capture/screen_capture.h"
#include "capture/window_detector.h"
#include "editor/annotations.h"
#include "editor/toolbar.h"
#include <functional>

namespace qs {

struct OverlayCallbacks {
    std::function<void(const PixelBuffer& image)> onCopy;
    std::function<void(const PixelBuffer& image)> onSave;
    std::function<void(const PixelBuffer& image)> onPin;
    std::function<void(const PixelBuffer& image)> onOcr;
    std::function<void(const RectI& screenRect)> onStartScrollCapture;
    std::function<void(const std::wstring& colorText)> onCopyColor;
    std::function<void()> onCancel;
};

class OverlayWindow {
public:
    OverlayWindow();
    ~OverlayWindow();

    // Capture screen & open fullscreen interactive screenshot overlay.
    bool start(HINSTANCE hInst, HWND ownerHwnd, const AppSettings& settings, OverlayCallbacks callbacks);
    void close();
    bool isActive() const { return hwnd_ != nullptr; }
    HWND hwnd() const { return hwnd_; }

private:
    enum class Phase {
        Hovering,       // Before first drag: smart window highlight + magnifier
        Selecting,      // Dragging new selection box
        Editing,        // Selection locked: resize/move/annotate/toolbar active
        MovingSel,      // Dragging inside selection to move it
        ResizingSel,    // Dragging one of 8 handles
        Drawing         // Actively dragging an annotation stroke/shape
    };

    enum class ResizeHandle {
        None = 0,
        TopLeft, Top, TopRight,
        Right, BottomRight, Bottom, BottomLeft, Left
    };

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK textEditSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uIdSubclass, DWORD_PTR dwRefData);

    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void releaseSessionResources();
    void abortActiveDrag(bool releaseCaptureIfHeld);
    void paint(HDC hdc);
    void redraw();
    void renderToBackbuffer();
    void drawSelectionChrome(Gdiplus::Graphics& g);
    void drawMagnifier(Gdiplus::Graphics& g);
    void drawDimensionBadge(Gdiplus::Graphics& g);

    void onLeftButtonDown(int x, int y);
    void onMouseMove(int x, int y);
    void onLeftButtonUp(int x, int y);
    void onLeftButtonDoubleClick(int x, int y);
    void onRightButtonUp(int x, int y);
    void onKeyDown(WPARAM vk);

    void handleToolbarAction(ToolbarAction action);
    void finishCopy();
    void finishSave();
    void finishPin();
    void finishOcr();
    void finishScrollCapture();
    void cancelCapture();

    // Inline IME-friendly text editor helpers
    void beginTextInput(int x, int y);
    void commitTextInput();
    void cancelTextInput();
    void resizeTextEditToContent();

    ResizeHandle hitTestHandles(int x, int y) const;
    HCURSOR cursorForHandle(ResizeHandle h) const;
    RectI clampRectToCanvas(const RectI& r) const;
    void updateToolbarLayout();

    HINSTANCE hInst_ = nullptr;
    HWND ownerHwnd_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND textEditHwnd_ = nullptr;
    HFONT textEditFont_ = nullptr;
    PointI textAnchor_{};

    AppSettings settings_;
    OverlayCallbacks callbacks_;

    ScreenSnapshot snapshot_;
    PixelBuffer dimmedPixels_;
    HBITMAP originalDib_ = nullptr;
    HBITMAP dimmedDib_ = nullptr;
    HBITMAP backbufferDib_ = nullptr;
    HDC memDc_ = nullptr;
    HDC srcDc_ = nullptr;

    WindowDetector windowDetector_;
    AnnotationStack annotations_;
    ToolbarState toolbarState_;
    FloatingToolbar toolbar_;

    Phase phase_ = Phase::Hovering;
    RectI hoverRect_{};
    RectI selRect_{};
    RectI dragStartSel_{};
    PointI dragStartPt_{};
    PointI cursorPt_{};
    ResizeHandle activeHandle_ = ResizeHandle::None;
    Annotation currentAnn_{};

    bool showHexColor_ = true;
    bool mouseMovedOnce_ = false;
    bool imeComposing_ = false;
    bool reselectingFromEdit_ = false;
    RectI priorEditSelRect_{};
    float dpiScale_ = 1.0f;
};

} // namespace qs

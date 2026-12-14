#pragma once

#include "common/types.h"
#include <functional>
#include <memory>

namespace Gdiplus {
class Bitmap;
}

namespace qs {

// Pure algorithmic vertical scroll stitcher (independently unit-testable!).
class ScrollStitcher {
public:
    struct StitchStepResult {
        bool appended = false;
        bool reachedBottom = false;
        int offsetY = 0;         // vertical scroll delta detected (pixels moved downward)
        int stickyHeaderH = 0;   // detected static top band height
        double matchScore = 0.0; // lower is better (MAD 0..255)
    };

    void reset(int maxTotalHeight = 24000);

    // Push a new captured frame of the same width & height.
    StitchStepResult pushFrame(const PixelBuffer& frame);

    const PixelBuffer& stitched() const { return stitched_; }
    // Move the stitched image out and release all internal frame buffers.
    PixelBuffer takeStitched();
    int frameCount() const { return frameCount_; }
    int consecutiveUnchanged() const { return unchangedStreak_; }
    void resetUnchangedStreak() { unchangedStreak_ = 0; }

private:
    PixelBuffer stitched_;
    PixelBuffer lastFrame_;
    std::vector<uint8_t> prevSigs_;
    std::vector<uint8_t> currSigsBuf_;
    int cachedSigWidth_ = 0;
    int cachedSigHeight_ = 0;
    int maxTotalHeight_ = 24000;
    int frameCount_ = 0;
    int unchangedStreak_ = 0;

    // Helper: estimate vertical scroll delta between prev and curr frames.
    // Returns best dy > 0, plus sticky top/bottom band estimates and MAD score.
    StitchStepResult findVerticalOverlap(const PixelBuffer& prev, const PixelBuffer& curr) const;
};

enum class ScrollFinishAction {
    Cancel = 0,
    Copy,
    Save,
    Pin
};

struct ScrollCaptureCallbacks {
    std::function<void(const PixelBuffer& image, ScrollFinishAction action)> onFinished;
};

// Interactive scrolling capture controller (click-through green border + live floating preview/control bar).
class ScrollCaptureController {
public:
    ScrollCaptureController();
    ~ScrollCaptureController();

    // Start scrolling capture for screenRect (in physical screen coordinates).
    bool start(HINSTANCE hInst, HWND ownerTrayHwnd, const RectI& screenRect, ScrollCaptureCallbacks callbacks);
    void stopAndDestroy();
    bool isActive() const { return active_; }

private:
    static LRESULT CALLBACK borderWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK panelWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void onTimerTick();
    bool captureAndStitchStep();
    void sendScrollWheel();
    bool isTargetUsable() const;
    void pauseAutoScroll(const wchar_t* status);
    void finishWith(ScrollFinishAction action);
    void updatePanelLayout();
    void paintPanel(HDC hdc);
    void paintBorder(HDC hdc);
    void handlePanelClick(int x, int y);
    void handlePanelMouseMove(int x, int y);

    HINSTANCE hInst_ = nullptr;
    HWND ownerHwnd_ = nullptr;
    HWND borderHwnd_ = nullptr;
    HWND panelHwnd_ = nullptr;
    HWND targetRootHwnd_ = nullptr;
    RectI captureRect_{};
    ScrollCaptureCallbacks callbacks_;
    ScrollStitcher stitcher_;

    bool active_ = false;
    bool autoScroll_ = false;
    bool paused_ = false;
    bool reachedBottom_ = false;
    int hoverBtn_ = -1;
    std::wstring statusText_;

    struct PanelButton {
        RectI rect;
        std::wstring label;
        int id = 0;
        bool primary = false;
        bool accent = false;
    };
    std::vector<PanelButton> buttons_;
    RectI previewArea_{};

    // Scaled preview cache so hover repaints never re-scale the long image
    std::unique_ptr<Gdiplus::Bitmap> cachedPreviewBmp_;
    int cachedPreviewFrame_ = -1;
    int cachedPreviewW_ = 0;
    int cachedPreviewH_ = 0;
};

} // namespace qs

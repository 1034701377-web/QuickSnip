#pragma once

#include "common/types.h"
#include <objidl.h>
#include <gdiplus.h>
#include <vector>

namespace qs {

enum class ToolbarAction {
    None = 0,
    ToolRect,
    ToolEllipse,
    ToolArrow,
    ToolBrush,
    ToolHighlighter,
    ToolMosaic,
    ToolText,
    ToolStepNumber,
    Undo,
    Redo,
    ScrollCapture,
    Ocr,
    Pin,
    Save,
    Cancel,
    Done
};

struct ToolbarState {
    ToolType activeTool = ToolType::None;
    ColorRGBA activeColor{234, 67, 53, 255};
    int strokeIndex = 1; // 0=thin(2px), 1=medium(4px), 2=thick(7px)
    int fontSizeIndex = 1; // 0=16, 1=22, 2=30
    MosaicMode mosaicMode = MosaicMode::Pixelate;
    bool canUndo = false;
    bool canRedo = false;

    int strokeWidthPx() const {
        static const int kSizes[3] = {2, 4, 7};
        return kSizes[strokeIndex < 0 ? 0 : (strokeIndex > 2 ? 2 : strokeIndex)];
    }
    int mosaicBrushRadius() const {
        static const int kRad[3] = {10, 18, 28};
        return kRad[strokeIndex < 0 ? 0 : (strokeIndex > 2 ? 2 : strokeIndex)];
    }
    int fontSizePx() const {
        static const int kFont[3] = {16, 22, 30};
        return kFont[fontSizeIndex < 0 ? 0 : (fontSizeIndex > 2 ? 2 : fontSizeIndex)];
    }
};

class FloatingToolbar {
public:
    // Recompute toolbar & optional sub-bar layout relative to selectionRect within bounds (buffer coords).
    void layout(const RectI& selectionRect, const RectI& canvasBounds, const ToolbarState& state, float dpiScale = 1.0f);

    // Draw main toolbar, sub-bar (if drawing tool active), and hover tooltip.
    void render(Gdiplus::Graphics& g, const ToolbarState& state, float dpiScale = 1.0f) const;

    // Hit test point (buffer coords). Updates hover state and returns true if hover changed.
    bool onMouseMove(int x, int y);

    // Handle left click at (x, y). Returns true if click was consumed by toolbar/sub-bar.
    // If a main action button was clicked, outAction is set.
    // If a sub-bar option (color/size/mosaic mode) was clicked, state is updated and outAction = None.
    bool onClick(int x, int y, ToolbarState& state, ToolbarAction& outAction) const;

    bool contains(int x, int y) const;
    RectI mainRect() const { return mainRect_; }
    RectI subRect() const { return subRect_; }

private:
    struct ButtonItem {
        ToolbarAction action = ToolbarAction::None;
        RectI rect;
        std::wstring tooltip;
        bool isSeparator = false;
    };

    struct SubOption {
        enum class Kind { Size, Color, MosaicPixel, MosaicBlur };
        Kind kind = Kind::Size;
        int index = 0;
        ColorRGBA color{};
        RectI rect;
        std::wstring tooltip;
    };

    RectI mainRect_{};
    RectI subRect_{};
    bool hasSubBar_ = false;
    std::vector<ButtonItem> buttons_;
    std::vector<SubOption> subOptions_;

    int hoverBtnIdx_ = -1;
    int hoverSubIdx_ = -1;

    static void drawIcon(Gdiplus::Graphics& g, ToolbarAction action, const RectI& r, const Gdiplus::Color& col, bool active);
};

} // namespace qs

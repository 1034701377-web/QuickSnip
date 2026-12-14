#pragma once

#include "common/types.h"
#include <vector>

namespace qs {

class WindowDetector {
public:
    // Snapshot visible windows (and child controls) in z-order before overlay appears.
    // excludeHwnd: optional window to skip.
    void captureWindowTree(HWND excludeHwnd = nullptr);

    // Find best matching window or child UI region under screen coordinate (x, y).
    // Returns virtualBounds fallback if nothing specific matches.
    RectI hitTest(int screenX, int screenY, const RectI& fallbackBounds) const;

    const std::vector<RectI>& windows() const { return rects_; }

private:
    std::vector<RectI> rects_;
};

} // namespace qs

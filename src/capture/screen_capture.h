#pragma once

#include "common/types.h"

namespace qs {

struct ScreenSnapshot {
    RectI virtualBounds; // Virtual desktop bounds in screen coordinates (may have negative left/top)
    PixelBuffer pixels;  // Width = virtualBounds.width(), Height = virtualBounds.height()
};

// Capture the full virtual desktop across all monitors into a 32-bit BGRA PixelBuffer.
bool captureVirtualScreen(ScreenSnapshot& outSnapshot);

// Capture a specific screen rectangle (in screen coordinates) into a 32-bit BGRA PixelBuffer.
bool captureScreenRect(const RectI& screenRect, PixelBuffer& outPixels);

} // namespace qs

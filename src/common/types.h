#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace qs {

struct PointI {
    int x = 0;
    int y = 0;
};

struct RectI {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    int width() const { return right - left; }
    int height() const { return bottom - top; }
    bool empty() const { return width() <= 0 || height() <= 0; }
    bool contains(int x, int y) const {
        return x >= left && x < right && y >= top && y < bottom;
    }
    RECT toWinRect() const { return RECT{left, top, right, bottom}; }
    static RectI fromWinRect(const RECT& r) { return RectI{r.left, r.top, r.right, r.bottom}; }
    static RectI normalized(int x1, int y1, int x2, int y2) {
        return RectI{
            x1 < x2 ? x1 : x2,
            y1 < y2 ? y1 : y2,
            x1 > x2 ? x1 : x2,
            y1 > y2 ? y1 : y2
        };
    }
};

struct ColorRGBA {
    uint8_t r = 255;
    uint8_t g = 59;
    uint8_t b = 48;
    uint8_t a = 255;
};

// 32-bit BGRA pixel buffer (top-down, stride = width * 4)
struct PixelBuffer {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgra; // size = width * height * 4

    bool valid() const {
        return width > 0 && height > 0 &&
               bgra.size() == static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    }

    int stride() const { return width * 4; }

    uint8_t* rowPtr(int y) {
        return bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
    }
    const uint8_t* rowPtr(int y) const {
        return bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
    }

    ColorRGBA getPixel(int x, int y) const {
        if (x < 0 || y < 0 || x >= width || y >= height || !valid()) {
            return ColorRGBA{0, 0, 0, 255};
        }
        const uint8_t* p = rowPtr(y) + static_cast<size_t>(x) * 4;
        return ColorRGBA{p[2], p[1], p[0], p[3]};
    }

    static PixelBuffer create(int w, int h) {
        PixelBuffer buf;
        if (w > 0 && h > 0) {
            buf.width = w;
            buf.height = h;
            buf.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
        }
        return buf;
    }

    PixelBuffer crop(const RectI& r) const {
        if (!valid() || r.empty()) return {};
        int x0 = r.left < 0 ? 0 : r.left;
        int y0 = r.top < 0 ? 0 : r.top;
        int x1 = r.right > width ? width : r.right;
        int y1 = r.bottom > height ? height : r.bottom;
        if (x1 <= x0 || y1 <= y0) return {};
        PixelBuffer out = PixelBuffer::create(x1 - x0, y1 - y0);
        const size_t rowBytes = static_cast<size_t>(out.width) * 4;
        for (int y = 0; y < out.height; ++y) {
            const uint8_t* src = rowPtr(y0 + y) + static_cast<size_t>(x0) * 4;
            uint8_t* dst = out.rowPtr(y);
            std::copy(src, src + rowBytes, dst);
        }
        return out;
    }
};

enum class ToolType {
    None = 0,
    Rect,
    Ellipse,
    Arrow,
    Brush,
    Highlighter,
    Mosaic,
    Text,
    StepNumber
};

enum class MosaicMode {
    Pixelate = 0,
    Blur = 1
};

struct Annotation {
    ToolType type = ToolType::None;
    ColorRGBA color{234, 67, 53, 255};
    int thickness = 3; // px (for brush/shape/mosaic brush radius scaling)
    int fontSize = 18; // pt/px for Text
    MosaicMode mosaicMode = MosaicMode::Pixelate;
    int stepNumber = 1;

    // Coordinates are in virtual-desktop-relative capture buffer space (0..captureW, 0..captureH)
    PointI start{};
    PointI end{};
    std::vector<PointI> points;
    std::wstring text;
};

struct AppSettings {
    UINT hotkeyModifiers = MOD_ALT; // Alt
    UINT hotkeyVk = 'P';            // P
    bool autoStart = true;
    std::wstring lastSaveDir;
    std::wstring defaultImageFormat = L"png"; // png / jpg / bmp
    std::wstring ocrLanguageTag = L"zh-Hans-CN";
    ColorRGBA accentColor{7, 193, 96, 255}; // WeChat green #07C160
};

// Standard WeChat-inspired 7-color annotation palette
inline const std::vector<ColorRGBA>& defaultPalette() {
    static const std::vector<ColorRGBA> kPalette = {
        {234, 67, 53, 255},   // Red
        {251, 188, 4, 255},   // Yellow
        {7, 193, 96, 255},    // Green (WeChat)
        {26, 115, 232, 255},  // Blue
        {156, 39, 176, 255},  // Purple
        {255, 255, 255, 255}, // White
        {32, 33, 36, 255}     // Dark/Black
    };
    return kPalette;
}

} // namespace qs

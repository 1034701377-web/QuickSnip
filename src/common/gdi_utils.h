#pragma once

#include "common/types.h"
#include <objidl.h>
#include <gdiplus.h>
#include <functional>

namespace qs {

// Initialize / shutdown GDI+ (RAII guard for main/tests)
class GdiPlusSession {
public:
    GdiPlusSession();
    ~GdiPlusSession();
    bool ok() const { return ok_; }
private:
    ULONG_PTR token_ = 0;
    bool ok_ = false;
};

// Lazy process-wide GDI+ lifecycle (avoids loading gdiplus.dll on silent boot until first use)
bool ensureGdiPlusInitialized();
void shutdownGdiPlus();

// Compact process heap and trim working set when returning to idle background state
void trimIdleMemory();

// Create a top-down 32-bit BGRA DIBSection HBITMAP from a PixelBuffer. Caller owns returned HBITMAP.
HBITMAP createDibFromBuffer(const PixelBuffer& buf, void** outBits = nullptr);

// Create a top-down 32-bit BGRA DIBSection of size (w,h). Caller owns HBITMAP.
HBITMAP createEmptyDib(int w, int h, void** outBits = nullptr);

// Copy pixels from an HBITMAP (top-down or bottom-up) into a PixelBuffer.
PixelBuffer bufferFromBitmap(HBITMAP hbmp, int w, int h);

// Create a Gdiplus::Bitmap viewing or cloning a PixelBuffer (clones safely so buffer lifetime is independent).
std::unique_ptr<Gdiplus::Bitmap> gdiplusBitmapFromBuffer(const PixelBuffer& buf);

// Copy a PixelBuffer to the Windows clipboard (CF_DIB + registered PNG format).
bool copyImageToClipboard(HWND owner, const PixelBuffer& buf);

// Read an image (CF_DIB / CF_DIBV5 / PNG) from the Windows clipboard.
bool readImageFromClipboard(HWND owner, PixelBuffer& outBuf);

// Copy Unicode text to the Windows clipboard.
bool copyTextToClipboard(HWND owner, const std::wstring& text);

// Encode PixelBuffer to PNG bytes in memory.
bool encodePngToMemory(const PixelBuffer& buf, std::vector<uint8_t>& outBytes);

// Save PixelBuffer to file (format inferred from extension: .png, .jpg/.jpeg, .bmp).
bool saveImageToFile(const PixelBuffer& buf, const std::wstring& filePath);

// Show standard Windows Save File dialog and save PixelBuffer. Updates lastSaveDir on success.
bool saveImageWithDialog(HWND owner, const PixelBuffer& buf, std::wstring& lastSaveDir, const std::wstring& defaultExt = L"png");

// Create a dimmed copy of a PixelBuffer (multiply RGB by factor, e.g. 0.52f).
PixelBuffer makeDimmedCopy(const PixelBuffer& src, float factor = 0.52f);

// Format default timestamp filename e.g. L"截图_20261215_003012.png"
std::wstring makeTimestampFilename(const std::wstring& ext = L"png");

// Format hotkey display string e.g. L"Alt+P"
std::wstring formatHotkey(UINT modifiers, UINT vk);

// Helper: convert ColorRGBA to Gdiplus::Color
inline Gdiplus::Color toGdiColor(const ColorRGBA& c) {
    return Gdiplus::Color(c.a, c.r, c.g, c.b);
}

// Helper: build rounded rectangle GraphicsPath
void addRoundedRectPath(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float radius);

// Helper: get DPI scale factor for a window or screen point (1.0 = 96 DPI)
float getDpiScaleForPoint(int x, int y);
float getDpiScaleForWindow(HWND hwnd);

} // namespace qs

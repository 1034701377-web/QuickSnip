#include "capture/screen_capture.h"
#include <cstring>
#include <emmintrin.h>
#include <utility>

namespace qs {

bool captureScreenRect(const RectI& screenRect, PixelBuffer& outPixels) {
    if (screenRect.empty()) {
        return false;
    }

    const int w = screenRect.width();
    const int h = screenRect.height();

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) {
        return false;
    }

    HDC memDc = CreateCompatibleDC(screenDc);
    if (!memDc) {
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (!dib || !dibBits) {
        if (dib) {
            DeleteObject(dib);
        }
        DeleteDC(memDc);
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    HGDIOBJ oldObj = SelectObject(memDc, dib);
    BOOL bltOk = BitBlt(
        memDc, 0, 0, w, h,
        screenDc, screenRect.left, screenRect.top,
        SRCCOPY | CAPTUREBLT);
    if (!bltOk) {
        bltOk = BitBlt(
            memDc, 0, 0, w, h,
            screenDc, screenRect.left, screenRect.top,
            SRCCOPY);
    }
    GdiFlush();

    bool result = false;
    if (bltOk) {
        PixelBuffer buf = PixelBuffer::create(w, h);
        if (buf.valid()) {
            const size_t pixelCount = static_cast<size_t>(w) * static_cast<size_t>(h);
            const uint8_t* src = static_cast<const uint8_t*>(dibBits);
            uint8_t* dst = buf.bgra.data();
            const __m128i alphaMask = _mm_set1_epi32(static_cast<int>(0xFF000000u));

            size_t i = 0;
            for (; i + 16 <= pixelCount; i += 16) {
                const size_t off = i * 4;
                const __m128i p0 = _mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(src + off)), alphaMask);
                const __m128i p1 = _mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(src + off + 16)), alphaMask);
                const __m128i p2 = _mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(src + off + 32)), alphaMask);
                const __m128i p3 = _mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(src + off + 48)), alphaMask);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + off), p0);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + off + 16), p1);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + off + 32), p2);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + off + 48), p3);
            }
            for (; i + 4 <= pixelCount; i += 4) {
                const size_t off = i * 4;
                const __m128i p = _mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(src + off)), alphaMask);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + off), p);
            }
            for (; i < pixelCount; ++i) {
                const size_t off = i * 4;
                dst[off + 0] = src[off + 0];
                dst[off + 1] = src[off + 1];
                dst[off + 2] = src[off + 2];
                dst[off + 3] = 255;
            }
            outPixels = std::move(buf);
            result = true;
        }
    }

    SelectObject(memDc, oldObj);
    DeleteObject(dib);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    return result;
}

bool captureVirtualScreen(ScreenSnapshot& outSnapshot) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    if (vw <= 0 || vh <= 0) {
        vx = 0;
        vy = 0;
        vw = GetSystemMetrics(SM_CXSCREEN);
        vh = GetSystemMetrics(SM_CYSCREEN);
    }
    if (vw <= 0 || vh <= 0) {
        return false;
    }

    const RectI bounds{vx, vy, vx + vw, vy + vh};
    PixelBuffer pixels;
    if (!captureScreenRect(bounds, pixels)) {
        return false;
    }

    outSnapshot.virtualBounds = bounds;
    outSnapshot.pixels = std::move(pixels);
    return true;
}

} // namespace qs

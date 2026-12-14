#pragma once

#include "common/types.h"
#include <objidl.h>
#include <gdiplus.h>
#include <functional>
#include <memory>
#include <vector>

namespace qs {

// Floating always-on-top pinned image window (WeChat 贴图 / Snipaste style).
class PinWindow {
public:
    PinWindow(HINSTANCE hInst, PixelBuffer image, PointI initialPos, std::wstring& sharedLastSaveDir);
    ~PinWindow();

    bool create(std::function<void(PinWindow*)> onClosed);
    void close();
    HWND hwnd() const { return hwnd_; }

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handleMessage(UINT msg, WPARAM wp, LPARAM lp);

    void paint(HDC hdc);
    void applyZoom(float newScale, POINT anchorScreen);
    void applyOpacity(uint8_t alpha);
    void showContextMenu(int screenX, int screenY);
    void showHudToast(const std::wstring& text);

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    PixelBuffer image_;
    std::unique_ptr<Gdiplus::Bitmap> gdipBitmap_;
    PointI initialPos_{};
    std::wstring& lastSaveDir_;
    std::function<void(PinWindow*)> onClosed_;

    float scale_ = 1.0f;
    uint8_t opacity_ = 255;
    bool dragging_ = false;
    POINT dragOffset_{};

    std::wstring hudText_;
    bool showHud_ = false;
    int modalDepth_ = 0;
    bool pendingDestroy_ = false;
};

class PinManager {
public:
    void createPin(HINSTANCE hInst, PixelBuffer image, PointI initialPos, std::wstring& lastSaveDir);
    void closeAll();
    size_t count() const { return pins_.size(); }

private:
    std::vector<std::unique_ptr<PinWindow>> pins_;
};

} // namespace qs

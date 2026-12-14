#include "capture/window_detector.h"
#include <dwmapi.h>
#include <algorithm>
#include <cwchar>
#include <mutex>

namespace qs {

namespace {

constexpr int kMinTopWindowSize = 8;
constexpr int kMinChildControlSize = 24;
constexpr size_t kMaxChildrenPerWindow = 256;
constexpr size_t kMaxCachedSnapshots = 8;

struct TopWindowEntry {
    RectI bounds;
    std::vector<RectI> children; // front-to-back within this top-level window
};

struct SnapshotCacheItem {
    const WindowDetector* owner = nullptr;
    const RectI* dataPtr = nullptr;
    size_t count = 0;
    std::vector<TopWindowEntry> tree;
};

std::mutex g_cacheMutex;
std::vector<SnapshotCacheItem> g_snapshotCache;

RectI getVirtualScreenRect() {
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
    return RectI{vx, vy, vx + vw, vy + vh};
}

RectI intersectRects(const RectI& a, const RectI& b) {
    const int left = std::max(a.left, b.left);
    const int top = std::max(a.top, b.top);
    const int right = std::min(a.right, b.right);
    const int bottom = std::min(a.bottom, b.bottom);
    if (right <= left || bottom <= top) {
        return RectI{};
    }
    return RectI{left, top, right, bottom};
}

bool sameRect(const RectI& a, const RectI& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

bool isWindowCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    const HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return SUCCEEDED(hr) && cloaked != 0;
}

bool getEffectiveWindowBounds(HWND hwnd, RectI& outRect) {
    RECT rc{};
    HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc));
    if (FAILED(hr)) {
        if (!GetWindowRect(hwnd, &rc)) {
            return false;
        }
    }
    outRect = RectI::fromWinRect(rc);
    return !outRect.empty();
}

struct ChildEnumContext {
    RectI parentBounds;
    std::vector<RectI>* outChildren = nullptr;
};

BOOL CALLBACK enumChildProc(HWND childHwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<ChildEnumContext*>(lParam);
    if (!ctx || !ctx->outChildren) {
        return FALSE;
    }
    if (ctx->outChildren->size() >= kMaxChildrenPerWindow) {
        return FALSE;
    }
    if (!IsWindowVisible(childHwnd) || IsIconic(childHwnd)) {
        return TRUE;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(childHwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TRANSPARENT) && (exStyle & WS_EX_LAYERED)) {
        return TRUE;
    }

    RECT rawRc{};
    if (!GetWindowRect(childHwnd, &rawRc)) {
        return TRUE;
    }

    const RectI clipped = intersectRects(RectI::fromWinRect(rawRc), ctx->parentBounds);
    if (clipped.width() < kMinChildControlSize || clipped.height() < kMinChildControlSize) {
        return TRUE;
    }

    // Skip child controls that practically match the entire top-level window frame
    if (clipped.width() >= ctx->parentBounds.width() - 4 &&
        clipped.height() >= ctx->parentBounds.height() - 4) {
        return TRUE;
    }

    for (const RectI& existing : *ctx->outChildren) {
        if (sameRect(existing, clipped)) {
            return TRUE;
        }
    }

    ctx->outChildren->push_back(clipped);
    return TRUE;
}

struct TopEnumContext {
    HWND excludeHwnd = nullptr;
    RectI virtualScreen;
    std::vector<TopWindowEntry> entries;
    std::vector<RectI> desktopFallbacks;
};

BOOL CALLBACK enumTopWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<TopEnumContext*>(lParam);
    if (!ctx) {
        return FALSE;
    }
    if (hwnd == ctx->excludeHwnd) {
        return TRUE;
    }
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || isWindowCloaked(hwnd)) {
        return TRUE;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TRANSPARENT) && (exStyle & WS_EX_LAYERED)) {
        return TRUE;
    }
    if (exStyle & WS_EX_LAYERED) {
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags)) {
            if ((flags & LWA_ALPHA) && alpha < 16) {
                return TRUE;
            }
        }
    }

    wchar_t className[128]{};
    GetClassNameW(hwnd, className, 128);
    if (std::wcscmp(className, L"SysShadow") == 0 ||
        std::wcscmp(className, L"IME") == 0 ||
        std::wcscmp(className, L"MSCTFIME UI") == 0) {
        return TRUE;
    }

    RectI rawBounds;
    if (!getEffectiveWindowBounds(hwnd, rawBounds)) {
        return TRUE;
    }

    const RectI clipped = intersectRects(rawBounds, ctx->virtualScreen);
    if (clipped.width() < kMinTopWindowSize || clipped.height() < kMinTopWindowSize) {
        return TRUE;
    }

    // Keep desktop background shells separate so empty desktop clicks fall back cleanly unless no other windows exist
    if (std::wcscmp(className, L"Progman") == 0 || std::wcscmp(className, L"WorkerW") == 0) {
        ctx->desktopFallbacks.push_back(clipped);
        return TRUE;
    }

    TopWindowEntry entry;
    entry.bounds = clipped;

    ChildEnumContext childCtx{clipped, &entry.children};
    EnumChildWindows(hwnd, enumChildProc, reinterpret_cast<LPARAM>(&childCtx));

    ctx->entries.push_back(std::move(entry));
    return TRUE;
}

} // namespace

void WindowDetector::captureWindowTree(HWND excludeHwnd) {
    rects_.clear();

    TopEnumContext enumCtx;
    enumCtx.excludeHwnd = excludeHwnd;
    enumCtx.virtualScreen = getVirtualScreenRect();
    EnumWindows(enumTopWindowsProc, reinterpret_cast<LPARAM>(&enumCtx));

    if (enumCtx.entries.empty() && !enumCtx.desktopFallbacks.empty()) {
        TopWindowEntry fallbackEntry;
        fallbackEntry.bounds = enumCtx.desktopFallbacks.front();
        enumCtx.entries.push_back(std::move(fallbackEntry));
    }

    for (const TopWindowEntry& top : enumCtx.entries) {
        rects_.push_back(top.bounds);
        for (const RectI& child : top.children) {
            rects_.push_back(child);
        }
    }

    std::lock_guard<std::mutex> lock(g_cacheMutex);
    auto it = std::find_if(g_snapshotCache.begin(), g_snapshotCache.end(),
        [this](const SnapshotCacheItem& item) {
            return item.owner == this || (item.dataPtr != nullptr && item.dataPtr == rects_.data());
        });
    if (it != g_snapshotCache.end()) {
        it->owner = this;
        it->dataPtr = rects_.data();
        it->count = rects_.size();
        it->tree = std::move(enumCtx.entries);
    } else {
        if (g_snapshotCache.size() >= kMaxCachedSnapshots) {
            g_snapshotCache.erase(g_snapshotCache.begin());
        }
        SnapshotCacheItem item;
        item.owner = this;
        item.dataPtr = rects_.data();
        item.count = rects_.size();
        item.tree = std::move(enumCtx.entries);
        g_snapshotCache.push_back(std::move(item));
    }
}

RectI WindowDetector::hitTest(int screenX, int screenY, const RectI& fallbackBounds) const {
    if (rects_.empty()) {
        return fallbackBounds;
    }

    {
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        for (const SnapshotCacheItem& item : g_snapshotCache) {
            if (item.dataPtr == rects_.data() && item.count == rects_.size()) {
                for (const TopWindowEntry& top : item.tree) {
                    if (!top.bounds.contains(screenX, screenY)) {
                        continue;
                    }
                    // Found topmost visible top-level window containing (screenX, screenY).
                    // Pick smallest enclosing child control inside this window, if any.
                    RectI best = top.bounds;
                    int64_t bestArea = static_cast<int64_t>(best.width()) * static_cast<int64_t>(best.height());
                    for (const RectI& child : top.children) {
                        if (child.contains(screenX, screenY)) {
                            const int64_t area = static_cast<int64_t>(child.width()) * static_cast<int64_t>(child.height());
                            if (area > 0 && area < bestArea) {
                                best = child;
                                bestArea = area;
                            }
                        }
                    }
                    return best;
                }
                return fallbackBounds;
            }
        }
    }

    // Fallback geometric scan if WindowDetector was copied
    for (size_t i = 0; i < rects_.size(); ++i) {
        if (rects_[i].contains(screenX, screenY)) {
            RectI best = rects_[i];
            int64_t bestArea = static_cast<int64_t>(best.width()) * static_cast<int64_t>(best.height());
            for (size_t j = i + 1; j < rects_.size(); ++j) {
                const RectI& cand = rects_[j];
                if (cand.left >= rects_[i].left && cand.top >= rects_[i].top &&
                    cand.right <= rects_[i].right && cand.bottom <= rects_[i].bottom) {
                    if (cand.contains(screenX, screenY)) {
                        const int64_t area = static_cast<int64_t>(cand.width()) * static_cast<int64_t>(cand.height());
                        if (area > 0 && area < bestArea) {
                            best = cand;
                            bestArea = area;
                        }
                    }
                } else {
                    break;
                }
            }
            return best;
        }
    }

    return fallbackBounds;
}

} // namespace qs

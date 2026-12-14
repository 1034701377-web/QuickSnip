#include "features/ocr_engine.h"
#include "common/gdi_utils.h"
#include "resources/resource.h"

#include <commctrl.h>
#include <objbase.h>
#include <unknwn.h>
#include <MemoryBuffer.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace qs {

namespace {

constexpr wchar_t kOcrPopupClass[] = L"QuickSnipOcrResultWnd";
constexpr UINT kMsgOcrCompleted = WM_APP + 1;
constexpr UINT kMsgOcrLangsReady = WM_APP + 2;

constexpr int kIdComboLang = 1001;
constexpr int kIdBtnRerun = 1002;
constexpr int kIdBtnCopyAll = 1003;
constexpr int kIdLblStatus = 1004;
constexpr int kIdEditText = 1005;

bool isCjkOrFullwidth(wchar_t ch) {
    const uint32_t cp = static_cast<uint32_t>(ch);
    if (cp >= 0x2E80 && cp <= 0x2FFF) return true; // CJK Radicals / Kangxi
    if (cp >= 0x3000 && cp <= 0x303F) return true; // CJK Symbols and Punctuation
    if (cp >= 0x3040 && cp <= 0x30FF) return true; // Hiragana / Katakana
    if (cp >= 0x3100 && cp <= 0x312F) return true; // Bopomofo
    if (cp >= 0x31A0 && cp <= 0x31BF) return true; // Bopomofo Extended
    if (cp >= 0x3200 && cp <= 0x33FF) return true; // Enclosed CJK
    if (cp >= 0x3400 && cp <= 0x4DBF) return true; // CJK Extension A
    if (cp >= 0x4E00 && cp <= 0x9FFF) return true; // CJK Unified Ideographs
    if (cp >= 0xF900 && cp <= 0xFAFF) return true; // CJK Compatibility Ideographs
    if (cp >= 0xFE30 && cp <= 0xFE4F) return true; // CJK Compatibility Forms
    if (cp >= 0xFF01 && cp <= 0xFF60) return true; // Fullwidth Forms & Punctuation
    if (cp >= 0xFFE0 && cp <= 0xFFE6) return true; // Fullwidth Symbols
    return false;
}

std::wstring normalizeSingleLine(const std::wstring& line) {
    if (line.empty()) {
        return {};
    }
    std::wstring out;
    out.reserve(line.size());
    for (size_t i = 0; i < line.size(); ++i) {
        const wchar_t ch = line[i];
        if (ch == L' ' && i > 0 && i + 1 < line.size() &&
            isCjkOrFullwidth(line[i - 1]) && isCjkOrFullwidth(line[i + 1])) {
            continue;
        }
        out.push_back(ch);
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\t')) {
        out.pop_back();
    }
    return out;
}

bool equalsIgnoreCase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) {
            return false;
        }
    }
    return true;
}

bool startsWithIgnoreCase(const std::wstring& str, const std::wstring& prefix) {
    if (str.size() < prefix.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::towlower(str[i]) != std::towlower(prefix[i])) {
            return false;
        }
    }
    return true;
}

PixelBuffer padSmallImageForOcr(const PixelBuffer& src) {
    constexpr int kMinDim = 64;
    if (src.width >= kMinDim && src.height >= kMinDim) {
        return src;
    }
    const int padX = std::max(12, (kMinDim - src.width + 1) / 2 + 8);
    const int padY = std::max(12, (kMinDim - src.height + 1) / 2 + 8);
    const int newW = src.width + padX * 2;
    const int newH = src.height + padY * 2;

    PixelBuffer padded = PixelBuffer::create(newW, newH);
    std::fill(padded.bgra.begin(), padded.bgra.end(), static_cast<uint8_t>(255));
    const size_t srcRowBytes = static_cast<size_t>(src.width) * 4;
    for (int y = 0; y < src.height; ++y) {
        uint8_t* dst = padded.rowPtr(padY + y) + static_cast<size_t>(padX) * 4;
        std::copy(src.rowPtr(y), src.rowPtr(y) + srcRowBytes, dst);
    }
    return padded;
}

PixelBuffer downscaleWidthIfNeeded(const PixelBuffer& src, int maxDim) {
    if (src.width <= maxDim || maxDim <= 0) {
        return src;
    }
    const double ratio = static_cast<double>(maxDim) / static_cast<double>(src.width);
    const int newW = maxDim;
    const int newH = std::max(1, static_cast<int>(std::lround(src.height * ratio)));
    PixelBuffer dst = PixelBuffer::create(newW, newH);
    for (int y = 0; y < newH; ++y) {
        const int sy = std::min(src.height - 1, static_cast<int>(y / ratio));
        const uint8_t* srcRow = src.rowPtr(sy);
        uint8_t* dstRow = dst.rowPtr(y);
        for (int x = 0; x < newW; ++x) {
            const int sx = std::min(src.width - 1, static_cast<int>(x / ratio));
            const uint8_t* sp = srcRow + static_cast<size_t>(sx) * 4;
            uint8_t* dp = dstRow + static_cast<size_t>(x) * 4;
            dp[0] = sp[0];
            dp[1] = sp[1];
            dp[2] = sp[2];
            dp[3] = sp[3];
        }
    }
    return dst;
}

void ensureProcessMta() {
    static std::once_flag s_once;
    std::call_once(s_once, []() {
        CO_MTA_USAGE_COOKIE cookie = nullptr;
        CoIncrementMTAUsage(&cookie);
    });
}

winrt::Windows::Graphics::Imaging::SoftwareBitmap createSoftwareBitmapFromBuffer(const PixelBuffer& buf) {
    using namespace winrt::Windows::Graphics::Imaging;

    SoftwareBitmap bitmap(
        BitmapPixelFormat::Bgra8,
        buf.width,
        buf.height,
        BitmapAlphaMode::Premultiplied);

    {
        BitmapBuffer bmpBuffer = bitmap.LockBuffer(BitmapBufferAccessMode::Write);
        const BitmapPlaneDescription plane = bmpBuffer.GetPlaneDescription(0);
        auto ref = bmpBuffer.CreateReference();
        auto byteAccess = ref.as<::Windows::Foundation::IMemoryBufferByteAccess>();

        BYTE* dstBytes = nullptr;
        UINT32 capacity = 0;
        winrt::check_hresult(byteAccess->GetBuffer(&dstBytes, &capacity));

        for (int y = 0; y < buf.height; ++y) {
            const uint8_t* srcRow = buf.rowPtr(y);
            uint8_t* dstRow = dstBytes + plane.StartIndex +
                              static_cast<size_t>(y) * static_cast<size_t>(plane.Stride);
            for (int x = 0; x < buf.width; ++x) {
                const uint8_t b = srcRow[x * 4 + 0];
                const uint8_t g = srcRow[x * 4 + 1];
                const uint8_t r = srcRow[x * 4 + 2];
                const uint8_t a = srcRow[x * 4 + 3];
                if (a == 255) {
                    dstRow[x * 4 + 0] = b;
                    dstRow[x * 4 + 1] = g;
                    dstRow[x * 4 + 2] = r;
                    dstRow[x * 4 + 3] = 255;
                } else if (a == 0) {
                    dstRow[x * 4 + 0] = 255;
                    dstRow[x * 4 + 1] = 255;
                    dstRow[x * 4 + 2] = 255;
                    dstRow[x * 4 + 3] = 255;
                } else {
                    dstRow[x * 4 + 0] = static_cast<uint8_t>((b * a + 255 * (255 - a)) / 255);
                    dstRow[x * 4 + 1] = static_cast<uint8_t>((g * a + 255 * (255 - a)) / 255);
                    dstRow[x * 4 + 2] = static_cast<uint8_t>((r * a + 255 * (255 - a)) / 255);
                    dstRow[x * 4 + 3] = 255;
                }
            }
        }
        ref.Close();
        bmpBuffer.Close();
    }

    return bitmap;
}

winrt::Windows::Media::Ocr::OcrEngine selectOcrEngine(const std::wstring& preferredLangTag) {
    using winrt::Windows::Globalization::Language;
    using winrt::Windows::Media::Ocr::OcrEngine;

    if (!preferredLangTag.empty()) {
        try {
            Language lang(preferredLangTag);
            if (OcrEngine::IsLanguageSupported(lang)) {
                auto eng = OcrEngine::TryCreateFromLanguage(lang);
                if (eng) {
                    return eng;
                }
            }
        } catch (...) {
        }

        // Try prefix match against installed recognizer languages (e.g. zh-Hans-CN <-> zh-Hans / zh-CN)
        try {
            auto available = OcrEngine::AvailableRecognizerLanguages();
            std::wstring primaryPrefix = preferredLangTag;
            const size_t dashPos = primaryPrefix.find(L'-');
            if (dashPos != std::wstring::npos) {
                primaryPrefix = primaryPrefix.substr(0, dashPos);
            }

            for (const auto& lang : available) {
                const std::wstring tag(lang.LanguageTag().c_str());
                if (equalsIgnoreCase(tag, preferredLangTag) ||
                    startsWithIgnoreCase(tag, preferredLangTag) ||
                    startsWithIgnoreCase(preferredLangTag, tag)) {
                    auto eng = OcrEngine::TryCreateFromLanguage(lang);
                    if (eng) {
                        return eng;
                    }
                }
            }

            if (!primaryPrefix.empty()) {
                for (const auto& lang : available) {
                    const std::wstring tag(lang.LanguageTag().c_str());
                    if (startsWithIgnoreCase(tag, primaryPrefix)) {
                        auto eng = OcrEngine::TryCreateFromLanguage(lang);
                        if (eng) {
                            return eng;
                        }
                    }
                }
            }
        } catch (...) {
        }
    }

    auto userEngine = OcrEngine::TryCreateFromUserProfileLanguages();
    if (userEngine) {
        return userEngine;
    }

    auto available = OcrEngine::AvailableRecognizerLanguages();
    if (available.Size() > 0) {
        return OcrEngine::TryCreateFromLanguage(available.GetAt(0));
    }
    return nullptr;
}

OcrResult runOcrOnMtaThread(const PixelBuffer& inputBuf, const std::wstring& preferredLangTag) {
    OcrResult result{};
    if (!inputBuf.valid()) {
        result.success = false;
        result.errorMessage = L"无效的图像缓冲区";
        return result;
    }

    ensureProcessMta();
    std::thread worker([&]() {
        try {
            using winrt::Windows::Media::Ocr::OcrEngine;
            auto engine = selectOcrEngine(preferredLangTag);
            if (!engine) {
                result.success = false;
                result.errorMessage = L"系统未安装可用的Windows OCR语言包";
                return;
            }

            result.usedLanguageTag = engine.RecognizerLanguage().LanguageTag().c_str();
            const int maxDim = static_cast<int>(OcrEngine::MaxImageDimension());

            PixelBuffer prepared = padSmallImageForOcr(inputBuf);
            if (maxDim > 0 && prepared.width > maxDim) {
                prepared = downscaleWidthIfNeeded(prepared, maxDim);
            }

            std::wstring rawJoined;
            const int sliceMaxH = (maxDim > 0) ? maxDim : prepared.height;
            int yOffset = 0;
            while (yOffset < prepared.height) {
                const int sliceH = std::min(sliceMaxH, prepared.height - yOffset);
                PixelBuffer slice = (yOffset == 0 && sliceH == prepared.height)
                    ? prepared
                    : prepared.crop(RectI{0, yOffset, prepared.width, yOffset + sliceH});

                auto softwareBmp = createSoftwareBitmapFromBuffer(slice);
                auto ocrRes = engine.RecognizeAsync(softwareBmp).get();
                auto lines = ocrRes.Lines();
                for (uint32_t i = 0; i < lines.Size(); ++i) {
                    if (!rawJoined.empty()) {
                        rawJoined += L"\r\n";
                    }
                    rawJoined += lines.GetAt(i).Text().c_str();
                }
                yOffset += sliceH;
            }

            result.text = normalizeCjkOcrText(rawJoined);
            result.success = true;
        } catch (const winrt::hresult_error& ex) {
            result.success = false;
            result.errorMessage = ex.message().c_str();
            if (result.errorMessage.empty()) {
                result.errorMessage = L"OCR识别执行失败";
            }
        } catch (...) {
            result.success = false;
            result.errorMessage = L"OCR识别发生未知异常";
        }
    });

    worker.join();
    return result;
}

std::mutex g_langCacheMtx;
std::vector<OcrLanguageInfo> g_langCache;

bool tryGetCachedOcrLanguages(std::vector<OcrLanguageInfo>& out) {
    std::lock_guard<std::mutex> lock(g_langCacheMtx);
    if (g_langCache.empty()) {
        return false;
    }
    out = g_langCache;
    return true;
}

} // namespace

// ============================================================================
// Public OCR API
// ============================================================================

std::vector<OcrLanguageInfo> listAvailableOcrLanguages() {
    std::vector<OcrLanguageInfo> langs;
    if (tryGetCachedOcrLanguages(langs)) {
        return langs;
    }
    ensureProcessMta();
    std::thread worker([&]() {
        try {
            auto available = winrt::Windows::Media::Ocr::OcrEngine::AvailableRecognizerLanguages();
            langs.reserve(available.Size());
            for (const auto& lang : available) {
                OcrLanguageInfo info;
                info.tag = lang.LanguageTag().c_str();
                info.displayName = lang.DisplayName().c_str();
                langs.push_back(std::move(info));
            }
        } catch (...) {
        }
    });
    worker.join();
    if (!langs.empty()) {
        std::lock_guard<std::mutex> lock(g_langCacheMtx);
        g_langCache = langs;
    }
    return langs;
}

std::wstring normalizeCjkOcrText(const std::wstring& rawText) {
    if (rawText.empty()) {
        return {};
    }

    std::vector<std::wstring> lines;
    std::wstring current;
    for (size_t i = 0; i < rawText.size(); ++i) {
        const wchar_t ch = rawText[i];
        if (ch == L'\r') {
            lines.push_back(normalizeSingleLine(current));
            current.clear();
            if (i + 1 < rawText.size() && rawText[i + 1] == L'\n') {
                ++i;
            }
        } else if (ch == L'\n') {
            lines.push_back(normalizeSingleLine(current));
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    lines.push_back(normalizeSingleLine(current));

    std::wstring joined;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) {
            joined += L"\r\n";
        }
        joined += lines[i];
    }
    return joined;
}

OcrResult recognizeTextFromImage(const PixelBuffer& buf, const std::wstring& preferredLangTag) {
    return runOcrOnMtaThread(buf, preferredLangTag);
}

// ============================================================================
// Modeless OCR Result Popup Window
// ============================================================================

namespace {

struct OcrAsyncPayload {
    uint64_t requestId = 0;
    OcrResult result;
};

struct OcrPopupState : std::enable_shared_from_this<OcrPopupState> {
    std::mutex mtx;
    HWND hwnd = nullptr;
    HWND comboLang = nullptr;
    HWND btnRerun = nullptr;
    HWND btnCopyAll = nullptr;
    HWND lblStatus = nullptr;
    HWND editResult = nullptr;

    HFONT uiFont = nullptr;
    HFONT editFont = nullptr;
    HBRUSH topBarBrush = nullptr;
    HBRUSH editBgBrush = nullptr;

    std::shared_ptr<const PixelBuffer> image;
    std::wstring preferredLangTag;
    std::vector<OcrLanguageInfo> languages;

    // Guarded by mtx: at most one worker per popup, latest request replaces any queued one
    uint64_t activeRequestId = 0;
    bool inFlight = false;
    bool hasPending = false;
    std::wstring pendingLang;
    std::optional<OcrAsyncPayload> completed;
};

LRESULT CALLBACK editSubclassProc(
    HWND hwnd,
    UINT msg,
    WPARAM wp,
    LPARAM lp,
    UINT_PTR /*uIdSubclass*/,
    DWORD_PTR dwRefData) {
    HWND parentHwnd = reinterpret_cast<HWND>(dwRefData);
    if (msg == WM_KEYDOWN) {
        if (wp == VK_ESCAPE) {
            if (parentHwnd && IsWindow(parentHwnd)) {
                PostMessageW(parentHwnd, WM_CLOSE, 0, 0);
            }
            return 0;
        }
        if (wp == 'A' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            SendMessageW(hwnd, EM_SETSEL, 0, -1);
            return 0;
        }
    } else if (msg == WM_CHAR) {
        // Suppress Ctrl+A ASCII 0x01 beep and Esc 0x1B beep
        if (wp == 0x01 || wp == 0x1B) {
            return 0;
        }
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, editSubclassProc, 1);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK childEscSubclassProc(
    HWND hwnd,
    UINT msg,
    WPARAM wp,
    LPARAM lp,
    UINT_PTR /*uIdSubclass*/,
    DWORD_PTR dwRefData) {
    HWND parentHwnd = reinterpret_cast<HWND>(dwRefData);
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        if (parentHwnd && IsWindow(parentHwnd)) {
            PostMessageW(parentHwnd, WM_CLOSE, 0, 0);
        }
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, childEscSubclassProc, 2);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void layoutOcrPopupControls(OcrPopupState& st) {
    if (!st.hwnd) {
        return;
    }
    RECT rc{};
    GetClientRect(st.hwnd, &rc);
    const int cw = rc.right - rc.left;
    const int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) {
        return;
    }

    const float scale = std::max(1.0f, getDpiScaleForWindow(st.hwnd));
    const int pad = static_cast<int>(std::lround(12.0f * scale));
    const int gap = static_cast<int>(std::lround(8.0f * scale));
    const int topBarH = static_cast<int>(std::lround(48.0f * scale));
    const int ctrlH = static_cast<int>(std::lround(28.0f * scale));
    const int ctrlY = (topBarH - ctrlH) / 2;

    const int comboW = static_cast<int>(std::lround(190.0f * scale));
    const int btnW = static_cast<int>(std::lround(88.0f * scale));

    int curX = pad;
    if (st.comboLang) {
        MoveWindow(st.comboLang, curX, ctrlY + static_cast<int>(2.0f * scale), comboW, static_cast<int>(220.0f * scale), TRUE);
        curX += comboW + gap;
    }
    if (st.btnRerun) {
        MoveWindow(st.btnRerun, curX, ctrlY, btnW, ctrlH, TRUE);
        curX += btnW + gap;
    }
    if (st.btnCopyAll) {
        MoveWindow(st.btnCopyAll, curX, ctrlY, btnW, ctrlH, TRUE);
        curX += btnW + gap;
    }
    if (st.lblStatus) {
        const int statusW = std::max(40, cw - pad - curX);
        const int lblH = static_cast<int>(std::lround(20.0f * scale));
        const int lblY = (topBarH - lblH) / 2 + static_cast<int>(2.0f * scale);
        MoveWindow(st.lblStatus, curX, lblY, statusW, lblH, TRUE);
    }
    if (st.editResult) {
        const int editTop = topBarH + static_cast<int>(1.0f * scale);
        const int editH = std::max(40, ch - editTop - pad);
        const int editW = std::max(40, cw - pad * 2);
        MoveWindow(st.editResult, pad, editTop + gap / 2, editW, std::max(20, editH - gap / 2), TRUE);
    }
}

void runOcrWorker(std::shared_ptr<OcrPopupState> state, uint64_t reqId, std::wstring langTag) {
    for (;;) {
        OcrResult res;
        try {
            res = recognizeTextFromImage(*state->image, langTag);
        } catch (...) {
            res.success = false;
            res.errorMessage = L"OCR识别发生未知异常";
        }

        std::lock_guard<std::mutex> lock(state->mtx);
        if (!state->hwnd) {
            state->inFlight = false;
            state->hasPending = false;
            return;
        }
        if (state->hasPending) {
            state->hasPending = false;
            langTag = std::move(state->pendingLang);
            reqId = state->activeRequestId;
            continue;
        }
        state->completed = OcrAsyncPayload{reqId, std::move(res)};
        state->inFlight = false;
        PostMessageW(state->hwnd, kMsgOcrCompleted, 0, 0);
        return;
    }
}

void startAsyncOcrRecognition(const std::shared_ptr<OcrPopupState>& state, const std::wstring& langTag) {
    if (!state || !state->hwnd) {
        return;
    }

    if (state->editResult) {
        SetWindowTextW(state->editResult, L"正在识别文字...");
    }
    if (state->lblStatus) {
        SetWindowTextW(state->lblStatus, L"正在识别...");
    }
    if (state->btnRerun) {
        EnableWindow(state->btnRerun, FALSE);
    }

    uint64_t reqId = 0;
    {
        std::lock_guard<std::mutex> lock(state->mtx);
        reqId = ++state->activeRequestId;
        if (state->inFlight) {
            state->hasPending = true;
            state->pendingLang = langTag;
            return;
        }
        state->inFlight = true;
    }

    try {
        std::thread(runOcrWorker, state, reqId, langTag).detach();
    } catch (...) {
        std::lock_guard<std::mutex> lock(state->mtx);
        state->inFlight = false;
        state->completed = OcrAsyncPayload{reqId, OcrResult{false, {}, L"无法启动识别线程", {}}};
        PostMessageW(state->hwnd, kMsgOcrCompleted, 0, 0);
    }
}

void fillLanguageCombo(OcrPopupState& st) {
    SendMessageW(st.comboLang, CB_RESETCONTENT, 0, 0);
    if (st.languages.empty()) {
        const std::wstring label = st.preferredLangTag.empty() ? L"系统默认语言" : st.preferredLangTag;
        SendMessageW(st.comboLang, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        SendMessageW(st.comboLang, CB_SETCURSEL, 0, 0);
        return;
    }
    int selectedIdx = 0;
    for (size_t i = 0; i < st.languages.size(); ++i) {
        const auto& info = st.languages[i];
        const std::wstring label = info.displayName.empty() ? info.tag : info.displayName;
        SendMessageW(st.comboLang, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (equalsIgnoreCase(info.tag, st.preferredLangTag) ||
            startsWithIgnoreCase(info.tag, st.preferredLangTag)) {
            selectedIdx = static_cast<int>(i);
        }
    }
    SendMessageW(st.comboLang, CB_SETCURSEL, static_cast<WPARAM>(selectedIdx), 0);
}

std::wstring getSelectedComboLangTag(const OcrPopupState& st) {
    if (!st.comboLang || st.languages.empty()) {
        return st.preferredLangTag;
    }
    const LRESULT sel = SendMessageW(st.comboLang, CB_GETCURSEL, 0, 0);
    if (sel != CB_ERR && static_cast<size_t>(sel) < st.languages.size()) {
        return st.languages[static_cast<size_t>(sel)].tag;
    }
    return st.preferredLangTag;
}

LRESULT CALLBACK ocrPopupWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    using PopupHolder = std::shared_ptr<OcrPopupState>;
    auto* holder = reinterpret_cast<PopupHolder*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    if (msg == WM_NCCREATE) {
        // Take ownership from the creator's unique_ptr exactly once
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto* owner = static_cast<std::unique_ptr<PopupHolder>*>(cs->lpCreateParams);
        holder = owner ? owner->release() : nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(holder));
        if (holder && *holder) {
            (*holder)->hwnd = hwnd;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    if (!holder || !(*holder)) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    std::shared_ptr<OcrPopupState> st = *holder;

    switch (msg) {
    case WM_CREATE: {
        const float scale = std::max(1.0f, getDpiScaleForWindow(hwnd));
        const int uiFontPx = -static_cast<int>(std::lround(13.0f * scale));
        const int editFontPx = -static_cast<int>(std::lround(14.0f * scale));

        st->uiFont = CreateFontW(
            uiFontPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        st->editFont = CreateFontW(
            editFontPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

        st->topBarBrush = CreateSolidBrush(RGB(245, 246, 248));
        st->editBgBrush = CreateSolidBrush(RGB(255, 255, 255));

        HINSTANCE hInst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));

        st->comboLang = CreateWindowExW(
            0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
            0, 0, 180, 200,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdComboLang)), hInst, nullptr);

        st->btnRerun = CreateWindowExW(
            0, L"BUTTON", L"重新识别",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 88, 28,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnRerun)), hInst, nullptr);

        st->btnCopyAll = CreateWindowExW(
            0, L"BUTTON", L"复制全部",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            0, 0, 88, 28,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnCopyAll)), hInst, nullptr);

        st->lblStatus = CreateWindowExW(
            0, L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
            0, 0, 160, 20,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdLblStatus)), hInst, nullptr);

        st->editResult = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", L"正在识别文字...",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
            0, 0, 400, 300,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdEditText)), hInst, nullptr);

        SendMessageW(st->comboLang, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);
        SendMessageW(st->btnRerun, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);
        SendMessageW(st->btnCopyAll, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);
        SendMessageW(st->lblStatus, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);
        SendMessageW(st->editResult, WM_SETFONT, reinterpret_cast<WPARAM>(st->editFont), TRUE);
        SendMessageW(st->editResult, EM_SETLIMITTEXT, 0, 0);

        SetWindowSubclass(st->editResult, editSubclassProc, 1, reinterpret_cast<DWORD_PTR>(hwnd));
        SetWindowSubclass(st->comboLang, childEscSubclassProc, 2, reinterpret_cast<DWORD_PTR>(hwnd));
        SetWindowSubclass(st->btnRerun, childEscSubclassProc, 2, reinterpret_cast<DWORD_PTR>(hwnd));
        SetWindowSubclass(st->btnCopyAll, childEscSubclassProc, 2, reinterpret_cast<DWORD_PTR>(hwnd));

        const bool haveLangs = tryGetCachedOcrLanguages(st->languages);
        fillLanguageCombo(*st);

        layoutOcrPopupControls(*st);
        startAsyncOcrRecognition(st, getSelectedComboLangTag(*st));

        if (!haveLangs) {
            // First open: enumerate installed OCR languages off the UI thread
            try {
                std::thread([state = st]() {
                    listAvailableOcrLanguages();
                    std::lock_guard<std::mutex> lock(state->mtx);
                    if (state->hwnd) {
                        PostMessageW(state->hwnd, kMsgOcrLangsReady, 0, 0);
                    }
                }).detach();
            } catch (...) {
            }
        }
        return 0;
    }

    case kMsgOcrLangsReady:
        if (st->languages.empty() && tryGetCachedOcrLanguages(st->languages)) {
            fillLanguageCombo(*st);
        }
        return 0;

    case WM_SIZE:
        layoutOcrPopupControls(*st);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        const float scale = std::max(1.0f, getDpiScaleForWindow(hwnd));
        mmi->ptMinTrackSize.x = static_cast<LONG>(std::lround(460.0f * scale));
        mmi->ptMinTrackSize.y = static_cast<LONG>(std::lround(280.0f * scale));
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdcStatic = reinterpret_cast<HDC>(wp);
        HWND ctrl = reinterpret_cast<HWND>(lp);
        if (ctrl == st->lblStatus) {
            SetBkMode(hdcStatic, TRANSPARENT);
            SetTextColor(hdcStatic, RGB(7, 150, 76));
            return reinterpret_cast<LRESULT>(st->topBarBrush);
        }
        SetBkColor(hdcStatic, RGB(255, 255, 255));
        return reinterpret_cast<LRESULT>(st->editBgBrush);
    }

    case WM_CTLCOLOREDIT: {
        HDC hdcEdit = reinterpret_cast<HDC>(wp);
        SetBkColor(hdcEdit, RGB(255, 255, 255));
        SetTextColor(hdcEdit, RGB(30, 33, 38));
        return reinterpret_cast<LRESULT>(st->editBgBrush);
    }

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const float scale = std::max(1.0f, getDpiScaleForWindow(hwnd));
        const int topBarH = static_cast<int>(std::lround(48.0f * scale));

        RECT topRc{0, 0, rc.right, topBarH};
        FillRect(hdc, &topRc, st->topBarBrush);

        RECT bodyRc{0, topBarH, rc.right, rc.bottom};
        FillRect(hdc, &bodyRc, st->editBgBrush);

        HPEN divPen = CreatePen(PS_SOLID, 1, RGB(223, 226, 232));
        HGDIOBJ oldPen = SelectObject(hdc, divPen);
        MoveToEx(hdc, 0, topBarH, nullptr);
        LineTo(hdc, rc.right, topBarH);
        SelectObject(hdc, oldPen);
        DeleteObject(divPen);

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == kIdBtnRerun && code == BN_CLICKED) {
            startAsyncOcrRecognition(st, getSelectedComboLangTag(*st));
            return 0;
        }
        if (id == kIdComboLang && code == CBN_SELCHANGE) {
            startAsyncOcrRecognition(st, getSelectedComboLangTag(*st));
            return 0;
        }
        if (id == kIdBtnCopyAll && code == BN_CLICKED) {
            if (st->editResult) {
                const int len = GetWindowTextLengthW(st->editResult);
                std::wstring buf(static_cast<size_t>(std::max(0, len)) + 1, L'\0');
                if (len > 0) {
                    GetWindowTextW(st->editResult, buf.data(), len + 1);
                    buf.resize(static_cast<size_t>(len));
                } else {
                    buf.clear();
                }
                if (copyTextToClipboard(hwnd, buf)) {
                    if (st->lblStatus) {
                        SetWindowTextW(st->lblStatus, L"已复制到剪贴板");
                        InvalidateRect(st->lblStatus, nullptr, TRUE);
                    }
                }
            }
            return 0;
        }
        break;
    }

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;

    case kMsgOcrCompleted: {
        std::optional<OcrAsyncPayload> payload;
        uint64_t activeId = 0;
        {
            std::lock_guard<std::mutex> lock(st->mtx);
            payload.swap(st->completed);
            activeId = st->activeRequestId;
        }
        if (!payload || payload->requestId != activeId) {
            return 0;
        }
        if (st->btnRerun) {
            EnableWindow(st->btnRerun, TRUE);
        }
        if (payload->result.success) {
            if (payload->result.text.empty()) {
                SetWindowTextW(st->editResult, L"");
                SetWindowTextW(st->lblStatus, L"未识别到文字");
            } else {
                SetWindowTextW(st->editResult, payload->result.text.c_str());
                SetWindowTextW(st->lblStatus, L"识别完成");
                SetFocus(st->editResult);
            }
        } else {
            const std::wstring errMsg = payload->result.errorMessage.empty()
                ? L"识别失败"
                : payload->result.errorMessage;
            SetWindowTextW(st->editResult, errMsg.c_str());
            SetWindowTextW(st->lblStatus, L"识别失败");
        }
        InvalidateRect(st->lblStatus, nullptr, TRUE);
        return 0;
    }

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY: {
        std::lock_guard<std::mutex> lock(st->mtx);
        st->hwnd = nullptr;
        st->hasPending = false;
        st->completed.reset();
        return 0;
    }

    case WM_NCDESTROY: {
        if (st->uiFont) {
            DeleteObject(st->uiFont);
            st->uiFont = nullptr;
        }
        if (st->editFont) {
            DeleteObject(st->editFont);
            st->editFont = nullptr;
        }
        if (st->topBarBrush) {
            DeleteObject(st->topBarBrush);
            st->topBarBrush = nullptr;
        }
        if (st->editBgBrush) {
            DeleteObject(st->editBgBrush);
            st->editBgBrush = nullptr;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        delete holder;
        return 0;
    }

    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

void showOcrResultWindow(
    HINSTANCE hInst,
    HWND ownerHwnd,
    PixelBuffer image,
    const std::wstring& preferredLangTag) {
    if (!image.valid()) {
        return;
    }

    HINSTANCE instance = hInst ? hInst : GetModuleHandleW(nullptr);
    HICON smallIcon = static_cast<HICON>(LoadImageW(
        instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    HICON bigIcon = static_cast<HICON>(LoadImageW(
        instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
        LR_DEFAULTCOLOR | LR_SHARED));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    if (!GetClassInfoExW(instance, kOcrPopupClass, &wc)) {
        wc = {};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = ocrPopupWndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = bigIcon ? bigIcon : LoadIconW(nullptr, IDI_APPLICATION);
        wc.hIconSm = smallIcon;
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = kOcrPopupClass;
        RegisterClassExW(&wc);
    }

    POINT cursorPt{};
    GetCursorPos(&cursorPt);
    const float scale = std::max(1.0f, getDpiScaleForPoint(cursorPt.x, cursorPt.y));
    const int winW = static_cast<int>(std::lround(620.0f * scale));
    const int winH = static_cast<int>(std::lround(420.0f * scale));

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    HMONITOR hMon = MonitorFromPoint(cursorPt, MONITOR_DEFAULTTONEAREST);
    RECT workArea{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        workArea = mi.rcWork;
    }

    const int x = workArea.left + ((workArea.right - workArea.left) - winW) / 2;
    const int y = workArea.top + ((workArea.bottom - workArea.top) - winH) / 2;

    auto state = std::make_shared<OcrPopupState>();
    state->image = std::make_shared<const PixelBuffer>(std::move(image));
    state->preferredLangTag = preferredLangTag.empty() ? L"zh-Hans-CN" : preferredLangTag;

    auto holder = std::make_unique<std::shared_ptr<OcrPopupState>>(state);
    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST,
        kOcrPopupClass,
        L"提取文字",
        WS_OVERLAPPEDWINDOW,
        x, y, winW, winH,
        ownerHwnd,
        nullptr,
        instance,
        &holder);
    if (!hwnd) {
        return; // holder is freed here only if WM_NCCREATE never took it
    }

    if (smallIcon) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    }
    if (bigIcon) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
    }

    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
}

} // namespace qs

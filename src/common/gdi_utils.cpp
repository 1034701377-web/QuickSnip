#include "common/gdi_utils.h"

#include <commdlg.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <algorithm>
#include <climits>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <emmintrin.h>
#include <mutex>

namespace qs {

namespace {

std::mutex g_gdiPlusMutex;
bool g_gdiPlusInitialized = false;
ULONG_PTR g_gdiPlusToken = 0;

std::wstring toLower(std::wstring s) {
    for (auto& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

bool getEncoderClsid(const wchar_t* mimeType, CLSID* outClsid) {
    if (!mimeType || !outClsid) return false;
    UINT num = 0;
    UINT size = 0;
    if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0) {
        return false;
    }
    std::vector<uint8_t> buffer(size);
    auto* encoders = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
    if (Gdiplus::GetImageEncoders(num, size, encoders) != Gdiplus::Ok) {
        return false;
    }
    for (UINT i = 0; i < num; ++i) {
        if (encoders[i].MimeType && std::wcscmp(encoders[i].MimeType, mimeType) == 0) {
            *outClsid = encoders[i].Clsid;
            return true;
        }
    }
    return false;
}

std::wstring getKnownPicturesOrDesktopDir() {
    PWSTR path = nullptr;
    const HRESULT hrPic = SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &path);
    if (path) {
        std::wstring result = SUCCEEDED(hrPic) ? std::wstring(path) : std::wstring{};
        CoTaskMemFree(path);
        path = nullptr;
        if (!result.empty()) return result;
    }
    const HRESULT hrDesk = SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &path);
    if (path) {
        std::wstring result = SUCCEEDED(hrDesk) ? std::wstring(path) : std::wstring{};
        CoTaskMemFree(path);
        if (!result.empty()) return result;
    }
    return {};
}

bool directoryExists(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool openClipboardWithRetry(HWND owner) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (OpenClipboard(owner)) {
            return true;
        }
        Sleep(10);
    }
    return false;
}

PixelBuffer decodeGdiplusBitmapToBuffer(Gdiplus::Bitmap& bmp) {
    const int w = static_cast<int>(bmp.GetWidth());
    const int h = static_cast<int>(bmp.GetHeight());
    if (w <= 0 || h <= 0) return {};

    PixelBuffer out = PixelBuffer::create(w, h);
    Gdiplus::Rect rect(0, 0, w, h);
    Gdiplus::BitmapData bd{};
    if (bmp.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        return {};
    }

    const size_t rowBytes = static_cast<size_t>(w) * 4;
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = static_cast<const uint8_t*>(bd.Scan0) + static_cast<ptrdiff_t>(y) * bd.Stride;
        std::memcpy(out.rowPtr(y), src, rowBytes);
    }
    bmp.UnlockBits(&bd);
    return out;
}

} // namespace

GdiPlusSession::GdiPlusSession() {
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&token_, &input, nullptr) == Gdiplus::Ok) {
        ok_ = true;
    }
}

GdiPlusSession::~GdiPlusSession() {
    if (ok_) {
        Gdiplus::GdiplusShutdown(token_);
        ok_ = false;
    }
}

bool ensureGdiPlusInitialized() {
    std::lock_guard<std::mutex> lock(g_gdiPlusMutex);
    if (g_gdiPlusInitialized) {
        return true;
    }
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&g_gdiPlusToken, &input, nullptr) == Gdiplus::Ok) {
        g_gdiPlusInitialized = true;
        return true;
    }
    return false;
}

void shutdownGdiPlus() {
    std::lock_guard<std::mutex> lock(g_gdiPlusMutex);
    if (g_gdiPlusInitialized) {
        Gdiplus::GdiplusShutdown(g_gdiPlusToken);
        g_gdiPlusToken = 0;
        g_gdiPlusInitialized = false;
    }
}

void trimIdleMemory() {
    HeapCompact(GetProcessHeap(), 0);
    SetProcessWorkingSetSizeEx(
        GetCurrentProcess(),
        static_cast<SIZE_T>(-1),
        static_cast<SIZE_T>(-1),
        0);
}

HBITMAP createEmptyDib(int w, int h, void** outBits) {
    if (outBits) *outBits = nullptr;
    if (w <= 0 || h <= 0) return nullptr;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);

    if (hbmp && bits) {
        std::memset(bits, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        if (outBits) *outBits = bits;
    }
    return hbmp;
}

HBITMAP createDibFromBuffer(const PixelBuffer& buf, void** outBits) {
    if (outBits) *outBits = nullptr;
    if (!buf.valid()) return nullptr;

    void* bits = nullptr;
    HBITMAP hbmp = createEmptyDib(buf.width, buf.height, &bits);
    if (!hbmp || !bits) {
        if (hbmp) DeleteObject(hbmp);
        return nullptr;
    }
    std::memcpy(bits, buf.bgra.data(), buf.bgra.size());
    if (outBits) *outBits = bits;
    return hbmp;
}

PixelBuffer bufferFromBitmap(HBITMAP hbmp, int w, int h) {
    if (!hbmp || w <= 0 || h <= 0) return {};

    PixelBuffer out = PixelBuffer::create(w, h);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC hdc = GetDC(nullptr);
    int rows = GetDIBits(hdc, hbmp, 0, static_cast<UINT>(h), out.bgra.data(), &bmi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc);

    if (rows == 0) return {};
    return out;
}

std::unique_ptr<Gdiplus::Bitmap> gdiplusBitmapFromBuffer(const PixelBuffer& buf) {
    if (!buf.valid()) return nullptr;

    auto bmp = std::make_unique<Gdiplus::Bitmap>(buf.width, buf.height, PixelFormat32bppARGB);
    if (!bmp || bmp->GetLastStatus() != Gdiplus::Ok) {
        return nullptr;
    }

    Gdiplus::Rect rect(0, 0, buf.width, buf.height);
    Gdiplus::BitmapData bd{};
    if (bmp->LockBits(&rect, Gdiplus::ImageLockModeWrite, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        return nullptr;
    }

    const size_t rowBytes = static_cast<size_t>(buf.width) * 4;
    for (int y = 0; y < buf.height; ++y) {
        uint8_t* dst = static_cast<uint8_t*>(bd.Scan0) + static_cast<ptrdiff_t>(y) * bd.Stride;
        std::memcpy(dst, buf.rowPtr(y), rowBytes);
    }
    bmp->UnlockBits(&bd);
    return bmp;
}

bool encodePngToMemory(const PixelBuffer& buf, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    auto bmp = gdiplusBitmapFromBuffer(buf);
    if (!bmp) return false;

    CLSID pngClsid{};
    if (!getEncoderClsid(L"image/png", &pngClsid)) return false;

    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) {
        return false;
    }

    bool ok = false;
    if (bmp->Save(stream, &pngClsid, nullptr) == Gdiplus::Ok) {
        LARGE_INTEGER zero{};
        ULARGE_INTEGER endPos{};
        if (SUCCEEDED(stream->Seek(zero, STREAM_SEEK_END, &endPos)) && endPos.QuadPart > 0) {
            HGLOBAL hGlobal = nullptr;
            if (SUCCEEDED(GetHGlobalFromStream(stream, &hGlobal)) && hGlobal) {
                void* ptr = GlobalLock(hGlobal);
                if (ptr) {
                    const size_t byteLen = static_cast<size_t>(endPos.QuadPart);
                    outBytes.resize(byteLen);
                    std::memcpy(outBytes.data(), ptr, byteLen);
                    GlobalUnlock(hGlobal);
                    ok = true;
                }
            }
        }
    }

    stream->Release();
    return ok;
}

bool copyImageToClipboard(HWND owner, const PixelBuffer& buf) {
    if (!buf.valid()) return false;

    const int w = buf.width;
    const int h = buf.height;

    // 1. Build 24-bit bottom-up BI_RGB CF_DIB for maximum compatibility across Windows apps.
    const size_t rowStride24 = ((static_cast<size_t>(w) * 3 + 3) / 4) * 4;
    const size_t pixelBytes = rowStride24 * static_cast<size_t>(h);
    const size_t dibTotalSize = sizeof(BITMAPINFOHEADER) + pixelBytes;

    HGLOBAL hDib = GlobalAlloc(GMEM_MOVEABLE, dibTotalSize);
    if (!hDib) return false;

    void* dibMem = GlobalLock(hDib);
    if (!dibMem) {
        GlobalFree(hDib);
        return false;
    }

    auto* bih = static_cast<BITMAPINFOHEADER*>(dibMem);
    std::memset(bih, 0, sizeof(BITMAPINFOHEADER));
    bih->biSize = sizeof(BITMAPINFOHEADER);
    bih->biWidth = w;
    bih->biHeight = h; // bottom-up
    bih->biPlanes = 1;
    bih->biBitCount = 24;
    bih->biCompression = BI_RGB;
    bih->biSizeImage = static_cast<DWORD>(pixelBytes);

    uint8_t* dibPixels = static_cast<uint8_t*>(dibMem) + sizeof(BITMAPINFOHEADER);
    const size_t rowBytes24 = static_cast<size_t>(w) * 3;
    const size_t padBytes = rowStride24 - rowBytes24;
    const size_t rowBytes32 = static_cast<size_t>(w) * 4;
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = buf.rowPtr(h - 1 - y);
        const uint8_t* srcEnd = src + rowBytes32;
        uint8_t* dst = dibPixels + static_cast<size_t>(y) * rowStride24;
        while (src < srcEnd) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
            src += 4;
            dst += 3;
        }
        for (size_t p = 0; p < padBytes; ++p) {
            dst[p] = 0;
        }
    }
    GlobalUnlock(hDib);

    // 2. Encode lossless PNG bytes for registered "PNG" format.
    HGLOBAL hPng = nullptr;
    std::vector<uint8_t> pngBytes;
    if (encodePngToMemory(buf, pngBytes) && !pngBytes.empty()) {
        hPng = GlobalAlloc(GMEM_MOVEABLE, pngBytes.size());
        if (hPng) {
            void* pngMem = GlobalLock(hPng);
            if (pngMem) {
                std::memcpy(pngMem, pngBytes.data(), pngBytes.size());
                GlobalUnlock(hPng);
            } else {
                GlobalFree(hPng);
                hPng = nullptr;
            }
        }
    }

    if (!openClipboardWithRetry(owner)) {
        GlobalFree(hDib);
        if (hPng) GlobalFree(hPng);
        return false;
    }

    EmptyClipboard();
    bool ok = false;
    if (SetClipboardData(CF_DIB, hDib)) {
        ok = true;
        hDib = nullptr;
    } else {
        GlobalFree(hDib);
    }

    if (hPng) {
        UINT pngFmt = RegisterClipboardFormatW(L"PNG");
        if (pngFmt != 0 && SetClipboardData(pngFmt, hPng)) {
            ok = true;
            hPng = nullptr;
        } else {
            GlobalFree(hPng);
        }
    }

    CloseClipboard();
    return ok;
}

bool readImageFromClipboard(HWND owner, PixelBuffer& outBuf) {
    outBuf = {};
    if (!openClipboardWithRetry(owner)) return false;

    bool ok = false;
    bool clipboardOpen = true;
    std::vector<uint8_t> pngBytes;
    const UINT pngFmt = RegisterClipboardFormatW(L"PNG");

    if (pngFmt != 0 && IsClipboardFormatAvailable(pngFmt)) {
        HANDLE hData = GetClipboardData(pngFmt);
        if (hData) {
            const SIZE_T sz = GlobalSize(hData);
            void* srcPtr = GlobalLock(hData);
            if (srcPtr && sz > 0) {
                pngBytes.resize(sz);
                std::memcpy(pngBytes.data(), srcPtr, sz);
            }
            if (srcPtr) GlobalUnlock(hData);
        }
    }

    if (!pngBytes.empty()) {
        CloseClipboard();
        clipboardOpen = false;

        HGLOBAL hCopy = GlobalAlloc(GMEM_MOVEABLE, pngBytes.size());
        if (hCopy) {
            void* dstPtr = GlobalLock(hCopy);
            if (dstPtr) {
                std::memcpy(dstPtr, pngBytes.data(), pngBytes.size());
                GlobalUnlock(hCopy);
                IStream* stream = nullptr;
                if (SUCCEEDED(CreateStreamOnHGlobal(hCopy, TRUE, &stream)) && stream) {
                    hCopy = nullptr; // owned by stream (fDeleteOnRelease = TRUE)
                    {
                        std::unique_ptr<Gdiplus::Bitmap> bmp(Gdiplus::Bitmap::FromStream(stream));
                        if (bmp && bmp->GetLastStatus() == Gdiplus::Ok) {
                            outBuf = decodeGdiplusBitmapToBuffer(*bmp);
                            ok = outBuf.valid();
                        }
                    }
                    stream->Release();
                }
            } else {
                GlobalUnlock(hCopy);
            }
            if (hCopy) GlobalFree(hCopy);
        }
    }

    if (!ok) {
        if (!clipboardOpen) {
            if (!openClipboardWithRetry(owner)) {
                return false;
            }
            clipboardOpen = true;
        }

        UINT dibFmt = 0;
        if (IsClipboardFormatAvailable(CF_DIBV5)) {
            dibFmt = CF_DIBV5;
        } else if (IsClipboardFormatAvailable(CF_DIB)) {
            dibFmt = CF_DIB;
        }

        if (dibFmt != 0) {
            HANDLE hData = GetClipboardData(dibFmt);
            if (hData) {
                const SIZE_T totalSize = GlobalSize(hData);
                const auto* base = static_cast<const uint8_t*>(GlobalLock(hData));
                if (base && totalSize >= sizeof(BITMAPINFOHEADER)) {
                    const auto* bih = reinterpret_cast<const BITMAPINFOHEADER*>(base);
                    const int w = bih->biWidth;
                    const bool heightValid = (bih->biHeight != LONG_MIN);
                    const bool topDown = (bih->biHeight < 0);
                    const int h = heightValid ? (topDown ? -bih->biHeight : bih->biHeight) : 0;
                    const WORD bpp = bih->biBitCount;
                    const DWORD comp = bih->biCompression;

                    if (w > 0 && h > 0 && bih->biSize >= sizeof(BITMAPINFOHEADER) && bih->biSize <= totalSize) {
                        size_t headerAndMasks = bih->biSize;
                        if (bih->biSize == sizeof(BITMAPINFOHEADER) && comp == BI_BITFIELDS) {
                            headerAndMasks += 12;
                        }
                        size_t paletteColors = bih->biClrUsed;
                        if (paletteColors == 0 && bpp <= 8) {
                            paletteColors = size_t{1} << bpp;
                        }
                        const size_t paletteBytes = paletteColors * sizeof(RGBQUAD);

                        if (headerAndMasks <= totalSize && paletteBytes <= totalSize - headerAndMasks) {
                            const size_t pixelOffset = headerAndMasks + paletteBytes;
                            const uint8_t* pixels = base + pixelOffset;
                            const size_t availBytes = totalSize - pixelOffset;

                            if (bpp == 24 && comp == BI_RGB) {
                                const size_t rowStride = ((static_cast<size_t>(w) * 3 + 3) / 4) * 4;
                                if (rowStride <= availBytes / static_cast<size_t>(h)) {
                                    outBuf = PixelBuffer::create(w, h);
                                    for (int y = 0; y < h; ++y) {
                                        const int srcY = topDown ? y : (h - 1 - y);
                                        const uint8_t* src = pixels + static_cast<size_t>(srcY) * rowStride;
                                        uint8_t* dst = outBuf.rowPtr(y);
                                        for (int x = 0; x < w; ++x) {
                                            const size_t x4 = static_cast<size_t>(x) * 4;
                                            const size_t x3 = static_cast<size_t>(x) * 3;
                                            dst[x4 + 0] = src[x3 + 0];
                                            dst[x4 + 1] = src[x3 + 1];
                                            dst[x4 + 2] = src[x3 + 2];
                                            dst[x4 + 3] = 255;
                                        }
                                    }
                                    ok = outBuf.valid();
                                }
                            } else if (bpp == 32 && (comp == BI_RGB || comp == BI_BITFIELDS)) {
                                const size_t rowStride = static_cast<size_t>(w) * 4;
                                if (rowStride <= availBytes / static_cast<size_t>(h)) {
                                    outBuf = PixelBuffer::create(w, h);
                                    bool anyNonZeroAlpha = false;
                                    for (int y = 0; y < h; ++y) {
                                        const int srcY = topDown ? y : (h - 1 - y);
                                        const uint8_t* src = pixels + static_cast<size_t>(srcY) * rowStride;
                                        uint8_t* dst = outBuf.rowPtr(y);
                                        std::memcpy(dst, src, rowStride);
                                        if (!anyNonZeroAlpha) {
                                            for (int x = 0; x < w; ++x) {
                                                if (dst[static_cast<size_t>(x) * 4 + 3] != 0) {
                                                    anyNonZeroAlpha = true;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                    if (!anyNonZeroAlpha) {
                                        for (size_t i = 3; i < outBuf.bgra.size(); i += 4) {
                                            outBuf.bgra[i] = 255;
                                        }
                                    }
                                    ok = outBuf.valid();
                                }
                            }
                        }
                    }
                }
                if (base) GlobalUnlock(hData);
            }
        }
    }

    if (clipboardOpen) {
        CloseClipboard();
    }
    return ok;
}

bool copyTextToClipboard(HWND owner, const std::wstring& text) {
    const size_t byteLen = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, byteLen);
    if (!hMem) return false;

    void* ptr = GlobalLock(hMem);
    if (!ptr) {
        GlobalFree(hMem);
        return false;
    }
    std::memcpy(ptr, text.c_str(), byteLen);
    GlobalUnlock(hMem);

    if (!openClipboardWithRetry(owner)) {
        GlobalFree(hMem);
        return false;
    }

    EmptyClipboard();
    bool ok = (SetClipboardData(CF_UNICODETEXT, hMem) != nullptr);
    if (!ok) {
        GlobalFree(hMem);
    }
    CloseClipboard();
    return ok;
}

bool saveImageToFile(const PixelBuffer& buf, const std::wstring& filePath) {
    if (!buf.valid() || filePath.empty()) return false;

    auto bmp = gdiplusBitmapFromBuffer(buf);
    if (!bmp) return false;

    std::wstring ext;
    const size_t dotPos = filePath.find_last_of(L'.');
    if (dotPos != std::wstring::npos) {
        ext = toLower(filePath.substr(dotPos));
    }

    const wchar_t* mime = L"image/png";
    bool isJpeg = false;
    if (ext == L".jpg" || ext == L".jpeg") {
        mime = L"image/jpeg";
        isJpeg = true;
    } else if (ext == L".bmp") {
        mime = L"image/bmp";
    }

    CLSID clsid{};
    if (!getEncoderClsid(mime, &clsid)) return false;

    if (isJpeg) {
        ULONG quality = 92;
        Gdiplus::EncoderParameters params{};
        params.Count = 1;
        params.Parameter[0].Guid = Gdiplus::EncoderQuality;
        params.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
        params.Parameter[0].NumberOfValues = 1;
        params.Parameter[0].Value = &quality;
        return bmp->Save(filePath.c_str(), &clsid, &params) == Gdiplus::Ok;
    }

    return bmp->Save(filePath.c_str(), &clsid, nullptr) == Gdiplus::Ok;
}

bool saveImageWithDialog(HWND owner, const PixelBuffer& buf, std::wstring& lastSaveDir, const std::wstring& defaultExt) {
    if (!buf.valid()) return false;

    std::wstring ext = toLower(defaultExt);
    if (!ext.empty() && ext[0] == L'.') ext.erase(0, 1);
    if (ext == L"jpeg") ext = L"jpg";
    if (ext != L"png" && ext != L"jpg" && ext != L"bmp") {
        ext = L"png";
    }

    DWORD filterIndex = 1;
    if (ext == L"jpg") filterIndex = 2;
    else if (ext == L"bmp") filterIndex = 3;

    wchar_t filePathBuf[MAX_PATH] = {};
    const std::wstring suggestedName = makeTimestampFilename(ext);
    wcsncpy_s(filePathBuf, suggestedName.c_str(), _TRUNCATE);

    std::wstring initDir = directoryExists(lastSaveDir) ? lastSaveDir : getKnownPicturesOrDesktopDir();

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"PNG图像 (*.png)\0*.png\0JPEG图像 (*.jpg)\0*.jpg\0BMP图像 (*.bmp)\0*.bmp\0";
    ofn.nFilterIndex = filterIndex;
    ofn.lpstrFile = filePathBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = initDir.empty() ? nullptr : initDir.c_str();
    ofn.lpstrDefExt = ext.c_str();
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetSaveFileNameW(&ofn)) {
        return false;
    }

    std::wstring chosenPath(filePathBuf);
    if (!saveImageToFile(buf, chosenPath)) {
        return false;
    }

    const size_t slashPos = chosenPath.find_last_of(L"\\/");
    if (slashPos != std::wstring::npos) {
        lastSaveDir = chosenPath.substr(0, slashPos);
    }
    return true;
}

PixelBuffer makeDimmedCopy(const PixelBuffer& src, float factor) {
    if (!src.valid()) return {};

    const float clamped = std::clamp(factor, 0.0f, 1.0f);
    const uint16_t scale = static_cast<uint16_t>(std::clamp(static_cast<int>(clamped * 256.0f + 0.5f), 0, 256));

    PixelBuffer out = PixelBuffer::create(src.width, src.height);
    const size_t pixelCount = static_cast<size_t>(src.width) * static_cast<size_t>(src.height);
    const uint8_t* srcPtr = src.bgra.data();
    uint8_t* dstPtr = out.bgra.data();

    const __m128i zero = _mm_setzero_si128();
    const __m128i scaleVec = _mm_set1_epi16(static_cast<short>(scale));
    const __m128i alphaMask = _mm_set1_epi32(static_cast<int>(0xFF000000u));

    size_t i = 0;
    for (; i + 4 <= pixelCount; i += 4) {
        const size_t off = i * 4;
        const __m128i px = _mm_loadu_si128(reinterpret_cast<const __m128i*>(srcPtr + off));
        __m128i lo = _mm_unpacklo_epi8(px, zero);
        __m128i hi = _mm_unpackhi_epi8(px, zero);
        lo = _mm_srli_epi16(_mm_mullo_epi16(lo, scaleVec), 8);
        hi = _mm_srli_epi16(_mm_mullo_epi16(hi, scaleVec), 8);
        const __m128i packed = _mm_or_si128(_mm_packus_epi16(lo, hi), alphaMask);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dstPtr + off), packed);
    }

    for (; i < pixelCount; ++i) {
        const size_t off = i * 4;
        dstPtr[off + 0] = static_cast<uint8_t>((static_cast<int>(srcPtr[off + 0]) * scale) >> 8);
        dstPtr[off + 1] = static_cast<uint8_t>((static_cast<int>(srcPtr[off + 1]) * scale) >> 8);
        dstPtr[off + 2] = static_cast<uint8_t>((static_cast<int>(srcPtr[off + 2]) * scale) >> 8);
        dstPtr[off + 3] = 255;
    }
    return out;
}

std::wstring makeTimestampFilename(const std::wstring& ext) {
    std::wstring cleanExt = ext;
    if (!cleanExt.empty() && cleanExt[0] == L'.') {
        cleanExt.erase(0, 1);
    }
    if (cleanExt.empty()) {
        cleanExt = L"png";
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);

    wchar_t buf[128] = {};
    std::swprintf(
        buf,
        sizeof(buf) / sizeof(buf[0]),
        L"截图_%04u%02u%02u_%02u%02u%02u.%ls",
        st.wYear,
        st.wMonth,
        st.wDay,
        st.wHour,
        st.wMinute,
        st.wSecond,
        cleanExt.c_str());
    return buf;
}

std::wstring formatHotkey(UINT modifiers, UINT vk) {
    std::wstring result;
    auto appendPart = [&result](const std::wstring& part) {
        if (part.empty()) return;
        if (!result.empty()) result += L"+";
        result += part;
    };

    if (modifiers & MOD_CONTROL) appendPart(L"Ctrl");
    if (modifiers & MOD_ALT) appendPart(L"Alt");
    if (modifiers & MOD_SHIFT) appendPart(L"Shift");
    if (modifiers & MOD_WIN) appendPart(L"Win");

    std::wstring keyName;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        keyName.push_back(static_cast<wchar_t>(vk));
    } else if (vk >= VK_F1 && vk <= VK_F24) {
        keyName = L"F" + std::to_wstring(vk - VK_F1 + 1);
    } else {
        switch (vk) {
            case VK_SPACE: keyName = L"Space"; break;
            case VK_RETURN: keyName = L"Enter"; break;
            case VK_TAB: keyName = L"Tab"; break;
            case VK_BACK: keyName = L"Backspace"; break;
            case VK_DELETE: keyName = L"Delete"; break;
            case VK_INSERT: keyName = L"Insert"; break;
            case VK_HOME: keyName = L"Home"; break;
            case VK_END: keyName = L"End"; break;
            case VK_PRIOR: keyName = L"PageUp"; break;
            case VK_NEXT: keyName = L"PageDown"; break;
            case VK_UP: keyName = L"Up"; break;
            case VK_DOWN: keyName = L"Down"; break;
            case VK_LEFT: keyName = L"Left"; break;
            case VK_RIGHT: keyName = L"Right"; break;
            case VK_SNAPSHOT: keyName = L"PrintScreen"; break;
            case VK_PAUSE: keyName = L"Pause"; break;
            default: {
                UINT scanCode = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
                switch (vk) {
                    case VK_DIVIDE:
                    case VK_NUMLOCK:
                        scanCode |= 0x100;
                        break;
                    default:
                        break;
                }
                wchar_t nameBuf[64] = {};
                if (scanCode != 0 && GetKeyNameTextW(static_cast<LONG>(scanCode << 16), nameBuf, 64) > 0) {
                    keyName = nameBuf;
                } else if (vk != 0) {
                    wchar_t hexBuf[16] = {};
                    std::swprintf(hexBuf, 16, L"VK_%02X", vk);
                    keyName = hexBuf;
                }
                break;
            }
        }
    }

    appendPart(keyName);
    return result;
}

void addRoundedRectPath(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float radius) {
    if (w <= 0.0f || h <= 0.0f) return;

    const float maxR = std::min(w, h) * 0.5f;
    const float r = std::min(radius, maxR);
    if (r <= 0.5f) {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }

    const float d = r * 2.0f;
    path.StartFigure();
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

float getDpiScaleForPoint(int x, int y) {
    HMONITOR hMon = MonitorFromPoint(POINT{x, y}, MONITOR_DEFAULTTONEAREST);
    if (hMon) {
        using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static const GetDpiForMonitorFn pGetDpiForMonitor = []() -> GetDpiForMonitorFn {
            HMODULE shcore = GetModuleHandleW(L"shcore.dll");
            if (!shcore) {
                shcore = LoadLibraryW(L"shcore.dll");
            }
            return shcore
                ? reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"))
                : nullptr;
        }();
        if (pGetDpiForMonitor) {
            UINT dpiX = 96;
            UINT dpiY = 96;
            if (SUCCEEDED(pGetDpiForMonitor(hMon, 0 /* MDT_EFFECTIVE_DPI */, &dpiX, &dpiY)) && dpiX > 0) {
                return static_cast<float>(dpiX) / 96.0f;
            }
        }
    }

    HDC hdc = GetDC(nullptr);
    const int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
    ReleaseDC(nullptr, hdc);
    return dpi > 0 ? static_cast<float>(dpi) / 96.0f : 1.0f;
}

float getDpiScaleForWindow(HWND hwnd) {
    if (hwnd && IsWindow(hwnd)) {
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
            auto pGetDpiForWindow = reinterpret_cast<GetDpiForWindowFn>(
                GetProcAddress(user32, "GetDpiForWindow"));
            if (pGetDpiForWindow) {
                const UINT dpi = pGetDpiForWindow(hwnd);
                if (dpi > 0) {
                    return static_cast<float>(dpi) / 96.0f;
                }
            }
        }
        RECT rc{};
        if (GetWindowRect(hwnd, &rc)) {
            return getDpiScaleForPoint((rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2);
        }
    }
    return getDpiScaleForPoint(0, 0);
}

} // namespace qs

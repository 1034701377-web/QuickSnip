#pragma once

#include "common/types.h"
#include <string>
#include <vector>

namespace qs {

struct OcrLanguageInfo {
    std::wstring tag;         // e.g. L"zh-Hans-CN"
    std::wstring displayName; // e.g. L"中文(简体，中国)"
};

struct OcrResult {
    bool success = false;
    std::wstring text;
    std::wstring errorMessage;
    std::wstring usedLanguageTag;
};

// List installed Windows OCR recognizer languages.
std::vector<OcrLanguageInfo> listAvailableOcrLanguages();

// Run Windows native OCR (Windows.Media.Ocr) on a 32-bit BGRA PixelBuffer.
// Synchronous wrapper safe to call from any MTA/STA worker thread.
OcrResult recognizeTextFromImage(const PixelBuffer& buf, const std::wstring& preferredLangTag = L"zh-Hans-CN");

// Post-process OCR line text (removes extraneous spaces between CJK characters).
std::wstring normalizeCjkOcrText(const std::wstring& rawText);

// Show a clean modeless OCR result popup window (async runs OCR so UI never freezes).
void showOcrResultWindow(HINSTANCE hInst, HWND ownerHwnd, PixelBuffer image, const std::wstring& preferredLangTag);

} // namespace qs

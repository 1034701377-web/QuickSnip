#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "common/types.h"
#include "common/gdi_utils.h"
#include "capture/screen_capture.h"
#include "capture/window_detector.h"
#include "capture/scroll_capture.h"
#include "editor/annotations.h"
#include "editor/toolbar.h"
#include "features/ocr_engine.h"
#include "app/tray_app.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct TestContext {
    fs::path outDir;
    bool hasCustomOutDir = false;
    int passed = 0;
    int failed = 0;
};

std::string toUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

void recordCheck(TestContext& ctx, bool ok, const char* expr, int line) {
    if (ok) {
        ++ctx.passed;
    } else {
        ++ctx.failed;
        std::cerr << "  [FAIL] line " << line << ": " << expr << "\n";
    }
}

#define QS_CHECK(ctx, expr) recordCheck((ctx), static_cast<bool>(expr), #expr, __LINE__)

int countDiffPixels(const qs::PixelBuffer& a, const qs::PixelBuffer& b, const qs::RectI& region) {
    if (!a.valid() || !b.valid() || a.width != b.width || a.height != b.height) return -1;
    int x0 = std::max(0, region.left);
    int y0 = std::max(0, region.top);
    int x1 = std::min(a.width, region.right);
    int y1 = std::min(a.height, region.bottom);
    int diff = 0;
    for (int y = y0; y < y1; ++y) {
        const uint8_t* pa = a.rowPtr(y);
        const uint8_t* pb = b.rowPtr(y);
        for (int x = x0; x < x1; ++x) {
            size_t idx = static_cast<size_t>(x) * 4;
            int d = std::abs(static_cast<int>(pa[idx + 0]) - static_cast<int>(pb[idx + 0]))
                  + std::abs(static_cast<int>(pa[idx + 1]) - static_cast<int>(pb[idx + 1]))
                  + std::abs(static_cast<int>(pa[idx + 2]) - static_cast<int>(pb[idx + 2]));
            if (d > 6) {
                ++diff;
            }
        }
    }
    return diff;
}

void forceOpaqueAlpha(qs::PixelBuffer& buf) {
    if (!buf.valid()) return;
    for (size_t i = 3; i < buf.bgra.size(); i += 4) {
        buf.bgra[i] = 255;
    }
}

qs::PixelBuffer drawDesktopMock(int w, int h) {
    qs::PixelBuffer buf = qs::PixelBuffer::create(w, h);
    {
        Gdiplus::Bitmap bmp(w, h, buf.stride(), PixelFormat32bppARGB, buf.bgra.data());
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        // Background gradient
        Gdiplus::LinearGradientBrush bgBrush(
            Gdiplus::Point(0, 0),
            Gdiplus::Point(w, h),
            Gdiplus::Color(255, 226, 234, 246),
            Gdiplus::Color(255, 200, 214, 235)
        );
        g.FillRectangle(&bgBrush, 0, 0, w, h);

        // Subtle coordinate grid
        Gdiplus::Pen gridPen(Gdiplus::Color(40, 90, 110, 140), 1.0f);
        for (int x = 0; x < w; x += 40) {
            g.DrawLine(&gridPen, x, 0, x, h);
        }
        for (int y = 0; y < h; y += 40) {
            g.DrawLine(&gridPen, 0, y, w, y);
        }

        // Mock application window
        const int winX = 95;
        const int winY = 65;
        const int winW = w - 190;
        const int winH = h - 130;
        Gdiplus::SolidBrush shadowBrush(Gdiplus::Color(45, 15, 23, 42));
        g.FillRectangle(&shadowBrush, winX + 6, winY + 8, winW, winH);

        Gdiplus::SolidBrush winBg(Gdiplus::Color(255, 250, 251, 253));
        g.FillRectangle(&winBg, winX, winY, winW, winH);

        Gdiplus::Pen winBorder(Gdiplus::Color(255, 195, 203, 216), 1.0f);
        g.DrawRectangle(&winBorder, winX, winY, winW, winH);

        // Window title bar
        Gdiplus::SolidBrush titleBar(Gdiplus::Color(255, 36, 44, 58));
        g.FillRectangle(&titleBar, winX, winY, winW, 38);

        Gdiplus::SolidBrush dotRed(Gdiplus::Color(255, 234, 67, 53));
        Gdiplus::SolidBrush dotYellow(Gdiplus::Color(255, 251, 188, 4));
        Gdiplus::SolidBrush dotGreen(Gdiplus::Color(255, 7, 193, 96));
        g.FillEllipse(&dotRed, winX + 14, winY + 13, 12, 12);
        g.FillEllipse(&dotYellow, winX + 34, winY + 13, 12, 12);
        g.FillEllipse(&dotGreen, winX + 54, winY + 13, 12, 12);

        Gdiplus::FontFamily fontFam(L"Microsoft YaHei UI");
        Gdiplus::Font titleFont(&fontFam, 13.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font bodyFont(&fontFam, 14.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush whiteText(Gdiplus::Color(255, 241, 245, 249));
        Gdiplus::SolidBrush darkText(Gdiplus::Color(255, 30, 41, 59));
        Gdiplus::SolidBrush mutedText(Gdiplus::Color(255, 100, 116, 139));

        g.DrawString(L"QuickSnip工作区预览", -1, &titleFont,
                     Gdiplus::PointF(static_cast<float>(winX + 82), static_cast<float>(winY + 10)),
                     &whiteText);

        // Left sidebar
        Gdiplus::SolidBrush sideBg(Gdiplus::Color(255, 239, 243, 248));
        g.FillRectangle(&sideBg, winX + 1, winY + 38, 155, winH - 39);
        Gdiplus::SolidBrush activePill(Gdiplus::Color(255, 217, 244, 229));
        g.FillRectangle(&activePill, winX + 14, winY + 58, 128, 32);
        g.DrawString(L"概览面板", -1, &bodyFont,
                     Gdiplus::PointF(static_cast<float>(winX + 26), static_cast<float>(winY + 65)),
                     &darkText);
        g.DrawString(L"截图历史", -1, &bodyFont,
                     Gdiplus::PointF(static_cast<float>(winX + 26), static_cast<float>(winY + 108)),
                     &mutedText);
        g.DrawString(L"文字识别", -1, &bodyFont,
                     Gdiplus::PointF(static_cast<float>(winX + 26), static_cast<float>(winY + 146)),
                     &mutedText);

        // Content cards
        Gdiplus::SolidBrush cardA(Gdiplus::Color(255, 255, 255, 255));
        Gdiplus::SolidBrush cardB(Gdiplus::Color(255, 241, 248, 255));
        g.FillRectangle(&cardA, winX + 178, winY + 58, 250, 150);
        g.DrawRectangle(&winBorder, winX + 178, winY + 58, 250, 150);
        g.FillRectangle(&cardB, winX + 448, winY + 58, 290, 150);
        g.DrawRectangle(&winBorder, winX + 448, winY + 58, 290, 150);

        // Colorful chart/bars inside cards
        Gdiplus::SolidBrush barBlue(Gdiplus::Color(255, 59, 130, 246));
        Gdiplus::SolidBrush barGreen(Gdiplus::Color(255, 16, 185, 129));
        Gdiplus::SolidBrush barAmber(Gdiplus::Color(255, 245, 158, 11));
        g.FillRectangle(&barBlue, winX + 196, winY + 115, 42, 72);
        g.FillRectangle(&barGreen, winX + 252, winY + 95, 42, 92);
        g.FillRectangle(&barAmber, winX + 308, winY + 130, 42, 57);

        g.DrawString(L"数据指标统计", -1, &bodyFont,
                     Gdiplus::PointF(static_cast<float>(winX + 194), static_cast<float>(winY + 70)),
                     &darkText);
        g.DrawString(L"敏感信息区域(马赛克验证)", -1, &bodyFont,
                     Gdiplus::PointF(static_cast<float>(winX + 464), static_cast<float>(winY + 70)),
                     &darkText);
        g.DrawString(L"Token: sk-test-99887766", -1, &bodyFont,
                     Gdiplus::PointF(static_cast<float>(winX + 464), static_cast<float>(winY + 110)),
                     &mutedText);
        g.DrawString(L"Secret: 192.168.10.42:8080", -1, &bodyFont,
                     Gdiplus::PointF(static_cast<float>(winX + 464), static_cast<float>(winY + 150)),
                     &mutedText);

        // Text line block for highlighter & text annotations
        g.DrawString(L"这是一行用于高亮标注测试的示例正文文本QuickSnip", -1, &bodyFont,
                     Gdiplus::PointF(static_cast<float>(winX + 180), static_cast<float>(winY + 305)),
                     &darkText);
    }
    forceOpaqueAlpha(buf);
    return buf;
}

qs::PixelBuffer drawSyntheticLongWebpage(int w, int h, int stickyH) {
    qs::PixelBuffer buf = qs::PixelBuffer::create(w, h);
    {
        Gdiplus::Bitmap bmp(w, h, buf.stride(), PixelFormat32bppARGB, buf.bgra.data());
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        Gdiplus::SolidBrush pageBg(Gdiplus::Color(255, 245, 247, 250));
        g.FillRectangle(&pageBg, 0, 0, w, h);

        Gdiplus::FontFamily fontFam(L"Microsoft YaHei UI");
        Gdiplus::Font cardFont(&fontFam, 15.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font subFont(&fontFam, 12.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

        // Distinct horizontal cards starting after sticky header
        const int cardH = 100;
        const int cardGap = 14;
        const int startY = stickyH + 12;
        int cardIdx = 0;
        for (int y = startY; y + cardH <= h; y += (cardH + cardGap)) {
            ++cardIdx;
            const uint8_t r = static_cast<uint8_t>(225 + (cardIdx * 17) % 30);
            const uint8_t gr = static_cast<uint8_t>(220 + (cardIdx * 29) % 35);
            const uint8_t b = static_cast<uint8_t>(225 + (cardIdx * 43) % 30);

            Gdiplus::SolidBrush cardBrush(Gdiplus::Color(255, r, gr, b));
            g.FillRectangle(&cardBrush, 16, y, w - 42, cardH);

            Gdiplus::Pen borderPen(Gdiplus::Color(255, 190, 198, 210), 1.0f);
            g.DrawRectangle(&borderPen, 16, y, w - 42, cardH);

            // Unique accent stripe color per card
            const uint8_t ar = static_cast<uint8_t>((cardIdx * 67) % 210 + 30);
            const uint8_t ag = static_cast<uint8_t>((cardIdx * 113) % 190 + 40);
            const uint8_t ab = static_cast<uint8_t>((cardIdx * 151) % 210 + 30);
            Gdiplus::SolidBrush accentBrush(Gdiplus::Color(255, ar, ag, ab));
            g.FillRectangle(&accentBrush, 16, y, 8, cardH);

            // Unique horizontal badge bars
            int barW1 = 110 + ((cardIdx * 53) % 180);
            int barW2 = 150 + ((cardIdx * 79) % 200);
            g.FillRectangle(&accentBrush, 38, y + 44, barW1, 12);
            Gdiplus::SolidBrush darkLine(Gdiplus::Color(255, 71, 85, 105));
            g.FillRectangle(&darkLine, 38, y + 66, barW2, 10);

            // Unique card number text
            wchar_t label[64]{};
            std::swprintf(label, 64, L"模块卡片 #%02d (Y=%d)", cardIdx, y);
            Gdiplus::SolidBrush textBrush(Gdiplus::Color(255, 24, 32, 48));
            g.DrawString(label, -1, &cardFont,
                         Gdiplus::PointF(38.0f, static_cast<float>(y + 14)),
                         &textBrush);

            wchar_t meta[64]{};
            std::swprintf(meta, 64, L"RowSpan:%d..%d", y, y + cardH);
            Gdiplus::SolidBrush metaBrush(Gdiplus::Color(255, 100, 116, 139));
            g.DrawString(meta, -1, &subFont,
                         Gdiplus::PointF(300.0f, static_cast<float>(y + 16)),
                         &metaBrush);
        }

        // Scrollbar track on the right 16px
        Gdiplus::SolidBrush trackBrush(Gdiplus::Color(255, 230, 234, 240));
        g.FillRectangle(&trackBrush, w - 16, stickyH, 16, h - stickyH);

        // Sticky header (0..stickyH) if stickyH > 0
        if (stickyH > 0) {
            Gdiplus::SolidBrush headerBg(Gdiplus::Color(255, 31, 41, 55));
            g.FillRectangle(&headerBg, 0, 0, w, stickyH);
            Gdiplus::SolidBrush headerAccent(Gdiplus::Color(255, 7, 193, 96));
            g.FillRectangle(&headerAccent, 0, stickyH - 3, w, 3);
            Gdiplus::SolidBrush headerText(Gdiplus::Color(255, 255, 255, 255));
            g.DrawString(L"QuickSnip长页面测试", -1, &cardFont,
                         Gdiplus::PointF(16.0f, 10.0f),
                         &headerText);
        }
    }
    forceOpaqueAlpha(buf);
    return buf;
}

qs::PixelBuffer sliceViewportWithSticky(const qs::PixelBuffer& fullPage, int scrollY, int viewH, int stickyH) {
    qs::PixelBuffer frame = qs::PixelBuffer::create(fullPage.width, viewH);
    const size_t rowBytes = static_cast<size_t>(fullPage.width) * 4;
    for (int y = 0; y < viewH; ++y) {
        int srcY = (y < stickyH) ? y : (scrollY + y);
        srcY = std::clamp(srcY, 0, fullPage.height - 1);
        const uint8_t* src = fullPage.rowPtr(srcY);
        uint8_t* dst = frame.rowPtr(y);
        std::copy(src, src + rowBytes, dst);
    }
    // Simulated moving scrollbar thumb inside right 14px
    int thumbY = stickyH + ((scrollY * (viewH - stickyH - 40)) / std::max(1, fullPage.height - viewH));
    for (int y = thumbY; y < std::min(viewH, thumbY + 36); ++y) {
        uint8_t* row = frame.rowPtr(y);
        for (int x = fullPage.width - 13; x < fullPage.width - 3; ++x) {
            uint8_t* p = row + static_cast<size_t>(x) * 4;
            p[0] = 160;
            p[1] = 160;
            p[2] = 160;
            p[3] = 255;
        }
    }
    return frame;
}

void test_pixel_buffer_and_gdi_utils(TestContext& ctx) {
    std::cout << "[RUN] test_pixel_buffer_and_gdi_utils\n";

    constexpr int kW = 128;
    constexpr int kH = 96;
    qs::PixelBuffer buf = qs::PixelBuffer::create(kW, kH);
    QS_CHECK(ctx, buf.valid());
    QS_CHECK(ctx, buf.stride() == kW * 4);

    for (int y = 0; y < kH; ++y) {
        uint8_t* row = buf.rowPtr(y);
        for (int x = 0; x < kW; ++x) {
            size_t idx = static_cast<size_t>(x) * 4;
            row[idx + 0] = static_cast<uint8_t>((x * 2 + y) & 0xFF);       // B
            row[idx + 1] = static_cast<uint8_t>((x + y * 3) & 0xFF);       // G
            row[idx + 2] = static_cast<uint8_t>((255 - x + y) & 0xFF);     // R
            row[idx + 3] = 255;                                            // A
        }
    }

    // crop
    qs::PixelBuffer cropped = buf.crop(qs::RectI{16, 12, 80, 60});
    QS_CHECK(ctx, cropped.valid());
    QS_CHECK(ctx, cropped.width == 64 && cropped.height == 48);
    {
        qs::ColorRGBA p0 = cropped.getPixel(0, 0);
        qs::ColorRGBA e0 = buf.getPixel(16, 12);
        qs::ColorRGBA p1 = cropped.getPixel(33, 21);
        qs::ColorRGBA e1 = buf.getPixel(49, 33);
        QS_CHECK(ctx, p0.r == e0.r && p0.g == e0.g && p0.b == e0.b && p0.a == 255);
        QS_CHECK(ctx, p1.r == e1.r && p1.g == e1.g && p1.b == e1.b && p1.a == 255);
    }

    // makeDimmedCopy
    qs::PixelBuffer dimmed = qs::makeDimmedCopy(buf, 0.5f);
    QS_CHECK(ctx, dimmed.valid() && dimmed.width == kW && dimmed.height == kH);
    {
        qs::ColorRGBA orig = buf.getPixel(40, 30);
        qs::ColorRGBA dim = dimmed.getPixel(40, 30);
        QS_CHECK(ctx, dim.a == 255);
        QS_CHECK(ctx, std::abs(static_cast<int>(dim.r) - static_cast<int>(orig.r) / 2) <= 2);
        QS_CHECK(ctx, std::abs(static_cast<int>(dim.g) - static_cast<int>(orig.g) / 2) <= 2);
        QS_CHECK(ctx, std::abs(static_cast<int>(dim.b) - static_cast<int>(orig.b) / 2) <= 2);
    }

    // createDibFromBuffer -> bufferFromBitmap exact pixel round-trip
    void* dibBits = nullptr;
    HBITMAP hbmp = qs::createDibFromBuffer(buf, &dibBits);
    QS_CHECK(ctx, hbmp != nullptr && dibBits != nullptr);
    if (hbmp) {
        qs::PixelBuffer roundTrip = qs::bufferFromBitmap(hbmp, kW, kH);
        QS_CHECK(ctx, roundTrip.valid());
        QS_CHECK(ctx, roundTrip.width == kW && roundTrip.height == kH);
        QS_CHECK(ctx, roundTrip.bgra == buf.bgra);
        DeleteObject(hbmp);
    }

    // encodePngToMemory magic header
    std::vector<uint8_t> pngBytes;
    QS_CHECK(ctx, qs::encodePngToMemory(buf, pngBytes));
    QS_CHECK(ctx, pngBytes.size() > 8);
    if (pngBytes.size() >= 4) {
        QS_CHECK(ctx, pngBytes[0] == 0x89 && pngBytes[1] == 0x50 && pngBytes[2] == 0x4E && pngBytes[3] == 0x47);
    }

    // saveImageToFile (.png, .jpg, .bmp)
    std::error_code ec;
    fs::path tempDir = fs::temp_directory_path(ec) / L"QuickSnipUnitTemp";
    fs::create_directories(tempDir, ec);
    const fs::path pngPath = tempDir / L"sample.png";
    const fs::path jpgPath = tempDir / L"sample.jpg";
    const fs::path bmpPath = tempDir / L"sample.bmp";
    QS_CHECK(ctx, qs::saveImageToFile(buf, pngPath.wstring()));
    QS_CHECK(ctx, qs::saveImageToFile(buf, jpgPath.wstring()));
    QS_CHECK(ctx, qs::saveImageToFile(buf, bmpPath.wstring()));
    QS_CHECK(ctx, fs::exists(pngPath) && fs::file_size(pngPath) > 0);
    QS_CHECK(ctx, fs::exists(jpgPath) && fs::file_size(jpgPath) > 0);
    QS_CHECK(ctx, fs::exists(bmpPath) && fs::file_size(bmpPath) > 0);
    fs::remove_all(tempDir, ec);

    // copyImageToClipboard + readImageFromClipboard round-trip
    QS_CHECK(ctx, qs::copyImageToClipboard(nullptr, buf));
    qs::PixelBuffer clipBuf;
    QS_CHECK(ctx, qs::readImageFromClipboard(nullptr, clipBuf));
    QS_CHECK(ctx, clipBuf.valid());
    QS_CHECK(ctx, clipBuf.width == kW && clipBuf.height == kH);
    if (clipBuf.valid() && clipBuf.width == kW && clipBuf.height == kH) {
        const qs::PointI samples[] = {{0, 0}, {17, 29}, {64, 48}, {127, 95}};
        for (const auto& pt : samples) {
            qs::ColorRGBA expected = buf.getPixel(pt.x, pt.y);
            qs::ColorRGBA actual = clipBuf.getPixel(pt.x, pt.y);
            QS_CHECK(ctx, expected.r == actual.r && expected.g == actual.g && expected.b == actual.b);
        }
    }

    // formatHotkey
    QS_CHECK(ctx, qs::formatHotkey(MOD_ALT, 'P') == L"Alt+P");
}

void test_annotations_and_visual_render(TestContext& ctx) {
    std::cout << "[RUN] test_annotations_and_visual_render\n";

    constexpr int kCanvasW = 960;
    constexpr int kCanvasH = 600;
    qs::PixelBuffer canvas = drawDesktopMock(kCanvasW, kCanvasH);
    const qs::RectI selection{80, 50, 880, 550}; // 800x500

    qs::AnnotationStack stack;
    QS_CHECK(ctx, !stack.canUndo() && !stack.canRedo());
    QS_CHECK(ctx, stack.nextStepNumber() == 1);

    // 1. Rect
    qs::Annotation annRect;
    annRect.type = qs::ToolType::Rect;
    annRect.color = qs::defaultPalette()[0]; // Red
    annRect.thickness = 4;
    annRect.start = {268, 120};
    annRect.end = {525, 278};
    stack.push(annRect);

    // 2. Ellipse
    qs::Annotation annEllipse;
    annEllipse.type = qs::ToolType::Ellipse;
    annEllipse.color = qs::defaultPalette()[3]; // Blue
    annEllipse.thickness = 4;
    annEllipse.start = {105, 118};
    annEllipse.end = {255, 220};
    stack.push(annEllipse);

    // 3. Arrow
    qs::Annotation annArrow;
    annArrow.type = qs::ToolType::Arrow;
    annArrow.color = qs::defaultPalette()[2]; // Green
    annArrow.thickness = 4;
    annArrow.start = {480, 340};
    annArrow.end = {360, 225};
    stack.push(annArrow);

    // 4. Brush
    qs::Annotation annBrush;
    annBrush.type = qs::ToolType::Brush;
    annBrush.color = qs::defaultPalette()[4]; // Purple
    annBrush.thickness = 4;
    for (int i = 0; i <= 12; ++i) {
        int px = 110 + i * 16;
        int py = 305 + static_cast<int>(std::sin(static_cast<double>(i) * 0.7) * 18.0);
        annBrush.points.push_back({px, py});
    }
    stack.push(annBrush);

    // 5. Highlighter
    qs::Annotation annHi;
    annHi.type = qs::ToolType::Highlighter;
    annHi.color = qs::defaultPalette()[1]; // Yellow
    annHi.thickness = 4;
    annHi.points = {{270, 378}, {420, 378}, {610, 378}};
    stack.push(annHi);

    // 6. Mosaic (Pixelate)
    qs::Annotation annPixelate;
    annPixelate.type = qs::ToolType::Mosaic;
    annPixelate.mosaicMode = qs::MosaicMode::Pixelate;
    annPixelate.thickness = 18;
    annPixelate.points = {{555, 180}, {650, 180}, {755, 180}};
    stack.push(annPixelate);

    // 7. Mosaic (Blur)
    qs::Annotation annBlur;
    annBlur.type = qs::ToolType::Mosaic;
    annBlur.mosaicMode = qs::MosaicMode::Blur;
    annBlur.thickness = 18;
    annBlur.points = {{555, 222}, {650, 222}, {755, 222}};
    stack.push(annBlur);

    // 8. Text (Chinese + English)
    qs::Annotation annText;
    annText.type = qs::ToolType::Text;
    annText.color = qs::defaultPalette()[0];
    annText.fontSize = 24;
    annText.start = {275, 430};
    annText.text = L"快截QuickSnip测试";
    stack.push(annText);

    // 9. StepNumber (1, 2)
    qs::Annotation step1;
    step1.type = qs::ToolType::StepNumber;
    step1.color = qs::defaultPalette()[0];
    step1.thickness = 4;
    step1.stepNumber = stack.nextStepNumber();
    QS_CHECK(ctx, step1.stepNumber == 1);
    step1.start = {262, 118};
    stack.push(step1);

    qs::Annotation step2;
    step2.type = qs::ToolType::StepNumber;
    step2.color = qs::defaultPalette()[3];
    step2.thickness = 4;
    step2.stepNumber = stack.nextStepNumber();
    QS_CHECK(ctx, step2.stepNumber == 2);
    step2.start = {545, 148};
    stack.push(step2);
    QS_CHECK(ctx, stack.nextStepNumber() == 3);

    // Test undo / redo invariants
    const size_t totalCount = stack.items().size();
    QS_CHECK(ctx, totalCount == 10);
    stack.undo();
    QS_CHECK(ctx, stack.items().size() == totalCount - 1);
    QS_CHECK(ctx, stack.canUndo() && stack.canRedo());
    QS_CHECK(ctx, stack.nextStepNumber() == 2);
    stack.redo();
    QS_CHECK(ctx, stack.items().size() == totalCount);
    QS_CHECK(ctx, !stack.canRedo());
    QS_CHECK(ctx, stack.nextStepNumber() == 3);

    // Push clears redo stack
    stack.undo();
    QS_CHECK(ctx, stack.canRedo());
    stack.push(step2);
    QS_CHECK(ctx, !stack.canRedo());
    QS_CHECK(ctx, stack.items().size() == totalCount);

    // Render final annotated image
    qs::PixelBuffer cleanCrop = canvas.crop(selection);
    qs::PixelBuffer annotated = qs::renderFinalAnnotatedImage(canvas, selection, stack);
    QS_CHECK(ctx, annotated.valid());
    QS_CHECK(ctx, annotated.width == selection.width() && annotated.height == selection.height());

    // Verify pixels actually changed inside each annotation region (cropped coordinates)
    auto toLocalRect = [&](int l, int t, int r, int b) {
        return qs::RectI{l - selection.left, t - selection.top, r - selection.left, b - selection.top};
    };
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(260, 112, 535, 286)) > 50); // Rect
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(100, 112, 260, 226)) > 50); // Ellipse
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(350, 215, 490, 350)) > 50); // Arrow
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(105, 280, 315, 330)) > 30); // Brush
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(265, 365, 615, 392)) > 50); // Highlighter
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(545, 162, 765, 200)) > 20); // Mosaic Pixelate
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(545, 204, 765, 242)) > 20); // Mosaic Blur
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(270, 425, 520, 465)) > 40); // Text
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(245, 100, 282, 138)) > 20); // Step 1
    QS_CHECK(ctx, countDiffPixels(cleanCrop, annotated, toLocalRect(528, 130, 565, 168)) > 20); // Step 2

    std::error_code ec;
    fs::create_directories(ctx.outDir, ec);
    const fs::path annotatedOut = ctx.outDir / L"annotated_preview.png";
    QS_CHECK(ctx, qs::saveImageToFile(annotated, annotatedOut.wstring()));

    // Render FloatingToolbar onto a 1200x720 composite screenshot mock
    constexpr int kMockW = 1200;
    constexpr int kMockH = 720;
    qs::PixelBuffer mockFull = drawDesktopMock(kMockW, kMockH);
    qs::PixelBuffer mockComposite = qs::makeDimmedCopy(mockFull, 0.52f);

    const qs::RectI selMock{140, 70, 1060, 540};
    // Restore clean brightness inside selection
    for (int y = selMock.top; y < selMock.bottom; ++y) {
        const uint8_t* src = mockFull.rowPtr(y) + static_cast<size_t>(selMock.left) * 4;
        uint8_t* dst = mockComposite.rowPtr(y) + static_cast<size_t>(selMock.left) * 4;
        std::copy(src, src + static_cast<size_t>(selMock.width()) * 4, dst);
    }

    qs::AnnotationStack mockStack;
    qs::Annotation mockRect = annRect;
    mockRect.start = {320, 150};
    mockRect.end = {620, 320};
    mockStack.push(mockRect);
    qs::Annotation mockStep = step1;
    mockStep.start = {315, 145};
    mockStack.push(mockStep);
    qs::Annotation mockText = annText;
    mockText.start = {340, 390};
    mockStack.push(mockText);

    qs::FloatingToolbar toolbar;
    qs::ToolbarState tbState;
    tbState.activeTool = qs::ToolType::Arrow;
    tbState.activeColor = qs::defaultPalette()[0];
    tbState.strokeIndex = 1;
    tbState.canUndo = true;
    tbState.canRedo = false;

    toolbar.layout(selMock, qs::RectI{0, 0, kMockW, kMockH}, tbState, 1.0f);
    const qs::RectI mainR = toolbar.mainRect();
    const qs::RectI subR = toolbar.subRect();
    QS_CHECK(ctx, !mainR.empty());
    QS_CHECK(ctx, !subR.empty());

    // Hover a button on main toolbar so tooltip renders
    bool hovered = false;
    const int hoverY = (mainR.top + mainR.bottom) / 2;
    for (int hx = mainR.left + 12; hx < mainR.right - 12; hx += 10) {
        if (toolbar.onMouseMove(hx, hoverY)) {
            hovered = true;
            break;
        }
    }
    QS_CHECK(ctx, hovered);

    // Draw overlay annotations, selection frame/handles, then capture baseline before toolbar render
    qs::PixelBuffer beforeToolbar;
    {
        Gdiplus::Bitmap bmp(kMockW, kMockH, mockComposite.stride(), PixelFormat32bppARGB, mockComposite.bgra.data());
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

        qs::renderOverlayAnnotations(g, mockFull, selMock, mockStack);

        Gdiplus::Pen selPen(Gdiplus::Color(255, 7, 193, 96), 2.0f);
        g.DrawRectangle(&selPen, selMock.left, selMock.top, selMock.width(), selMock.height());

        const int midX = (selMock.left + selMock.right) / 2;
        const int midY = (selMock.top + selMock.bottom) / 2;
        const qs::PointI handles[8] = {
            {selMock.left, selMock.top}, {midX, selMock.top}, {selMock.right, selMock.top},
            {selMock.right, midY}, {selMock.right, selMock.bottom}, {midX, selMock.bottom},
            {selMock.left, selMock.bottom}, {selMock.left, midY}
        };
        Gdiplus::SolidBrush hFill(Gdiplus::Color(255, 255, 255, 255));
        Gdiplus::Pen hBorder(Gdiplus::Color(255, 7, 193, 96), 1.5f);
        for (const auto& hp : handles) {
            g.FillRectangle(&hFill, hp.x - 4, hp.y - 4, 8, 8);
            g.DrawRectangle(&hBorder, hp.x - 4, hp.y - 4, 8, 8);
        }

        beforeToolbar = mockComposite;
        toolbar.render(g, tbState, 1.0f);
    }
    forceOpaqueAlpha(mockComposite);

    QS_CHECK(ctx, countDiffPixels(beforeToolbar, mockComposite, mainR) > 100);
    QS_CHECK(ctx, countDiffPixels(beforeToolbar, mockComposite, subR) > 50);

    const fs::path toolbarOut = ctx.outDir / L"toolbar_preview.png";
    QS_CHECK(ctx, qs::saveImageToFile(mockComposite, toolbarOut.wstring()));
}

void test_scroll_stitcher(TestContext& ctx) {
    std::cout << "[RUN] test_scroll_stitcher\n";

    // Part A: Sticky top header (40px) + variable offsets + 2 duplicate bottom frames
    constexpr int kPageW = 520;
    constexpr int kPageH = 2200;
    constexpr int kViewH = 500;
    constexpr int kStickyH = 40;
    const qs::PixelBuffer webpage = drawSyntheticLongWebpage(kPageW, kPageH, kStickyH);

    qs::ScrollStitcher stitcher;
    stitcher.reset(24000);

    const int offsets[] = {160, 210, 140, 185, 195};
    int scrollY = 0;

    qs::PixelBuffer frame0 = sliceViewportWithSticky(webpage, scrollY, kViewH, kStickyH);
    stitcher.pushFrame(frame0);
    QS_CHECK(ctx, stitcher.frameCount() == 1);
    QS_CHECK(ctx, stitcher.stitched().valid() && stitcher.stitched().height == kViewH);

    for (int dy : offsets) {
        scrollY += dy;
        qs::PixelBuffer frame = sliceViewportWithSticky(webpage, scrollY, kViewH, kStickyH);
        auto res = stitcher.pushFrame(frame);
        QS_CHECK(ctx, res.appended);
        QS_CHECK(ctx, !res.reachedBottom);
        QS_CHECK(ctx, std::abs(res.offsetY - dy) <= 2);
        QS_CHECK(ctx, res.stickyHeaderH > 0);
    }

    const int expectedTotalH = kViewH + scrollY; // 500 + 890 = 1390
    QS_CHECK(ctx, std::abs(stitcher.stitched().height - expectedTotalH) <= 6);

    // Verify sticky header is preserved at top (y=10) and NOT duplicated into interior seam zones
    const qs::PixelBuffer& stitched = stitcher.stitched();
    auto isDarkHeaderRow = [](const qs::PixelBuffer& img, int y) {
        if (y < 0 || y >= img.height) return false;
        long sum = 0;
        int samples = 0;
        for (int x = 200; x < img.width - 30; x += 8) {
            qs::ColorRGBA c = img.getPixel(x, y);
            sum += (c.r + c.g + c.b) / 3;
            ++samples;
        }
        return samples > 0 && (sum / samples) < 80;
    };
    QS_CHECK(ctx, isDarkHeaderRow(stitched, 10));
    for (int checkY = 100; checkY < stitched.height - 20; checkY += 20) {
        QS_CHECK(ctx, !isDarkHeaderRow(stitched, checkY));
    }

    // Two identical bottom frames
    qs::PixelBuffer bottomFrame = sliceViewportWithSticky(webpage, scrollY, kViewH, kStickyH);
    auto dup1 = stitcher.pushFrame(bottomFrame);
    QS_CHECK(ctx, dup1.reachedBottom && !dup1.appended);
    QS_CHECK(ctx, stitcher.consecutiveUnchanged() == 1);

    auto dup2 = stitcher.pushFrame(bottomFrame);
    QS_CHECK(ctx, dup2.reachedBottom && !dup2.appended);
    QS_CHECK(ctx, stitcher.consecutiveUnchanged() >= 2);

    {
        std::error_code ec;
        fs::create_directories(ctx.outDir, ec);
        const fs::path scrollOut = ctx.outDir / L"scroll_stitched_preview.png";
        QS_CHECK(ctx, qs::saveImageToFile(stitched, scrollOut.wstring()));
    }

    // Part B: Non-sticky scroll sequence (exact height verification)
    const qs::PixelBuffer plainPage = drawSyntheticLongWebpage(400, 1000, 0);
    qs::ScrollStitcher plainStitcher;
    plainStitcher.reset(10000);
    constexpr int kPlainViewH = 300;
    for (int sy = 0; sy <= 360; sy += 120) {
        qs::PixelBuffer f = sliceViewportWithSticky(plainPage, sy, kPlainViewH, 0);
        auto res = plainStitcher.pushFrame(f);
        if (sy > 0) {
            QS_CHECK(ctx, res.appended);
            QS_CHECK(ctx, std::abs(res.offsetY - 120) <= 1);
            QS_CHECK(ctx, res.stickyHeaderH == 0);
        }
    }
    QS_CHECK(ctx, plainStitcher.stitched().height == 660);
}

void test_window_detector_and_screen_capture(TestContext& ctx) {
    std::cout << "[RUN] test_window_detector_and_screen_capture\n";

    qs::ScreenSnapshot snap;
    QS_CHECK(ctx, qs::captureVirtualScreen(snap));
    QS_CHECK(ctx, !snap.virtualBounds.empty());
    QS_CHECK(ctx, snap.pixels.valid());
    QS_CHECK(ctx, snap.pixels.width == snap.virtualBounds.width());
    QS_CHECK(ctx, snap.pixels.height == snap.virtualBounds.height());

    bool allOpaque = true;
    for (size_t i = 3; i < snap.pixels.bgra.size(); i += 4) {
        if (snap.pixels.bgra[i] != 255) {
            allOpaque = false;
            break;
        }
    }
    QS_CHECK(ctx, allOpaque);

    qs::WindowDetector detector;
    detector.captureWindowTree();
    const int cx = snap.virtualBounds.left + snap.virtualBounds.width() / 2;
    const int cy = snap.virtualBounds.top + snap.virtualBounds.height() / 2;
    qs::RectI hit = detector.hitTest(cx, cy, snap.virtualBounds);
    QS_CHECK(ctx, !hit.empty());
    QS_CHECK(ctx, hit.width() > 0 && hit.height() > 0);
}

void test_ocr_engine(TestContext& ctx) {
    std::cout << "[RUN] test_ocr_engine\n";

    auto langs = qs::listAvailableOcrLanguages();
    std::cout << "  Installed OCR languages (" << langs.size() << "):";
    for (const auto& l : langs) {
        std::cout << " " << toUtf8(l.tag);
    }
    std::cout << "\n";

    // Test CJK space normalization
    const std::wstring normalized = qs::normalizeCjkOcrText(L"微 信 截 图 Alt+P 功 能");
    std::cout << "  Normalized OCR text: \"" << toUtf8(normalized) << "\"\n";
    QS_CHECK(ctx, normalized.find(L"微信截图") != std::wstring::npos);
    QS_CHECK(ctx, normalized.find(L"Alt+P") != std::wstring::npos);
    QS_CHECK(ctx, normalized.find(L"功能") != std::wstring::npos);
    QS_CHECK(ctx, normalized.find(L"微 信") == std::wstring::npos);
    QS_CHECK(ctx, normalized.find(L"功 能") == std::wstring::npos);

    // Render crisp white 600x180 buffer with large black text for Windows OCR
    constexpr int kOcrW = 600;
    constexpr int kOcrH = 180;
    qs::PixelBuffer ocrBuf = qs::PixelBuffer::create(kOcrW, kOcrH);
    {
        Gdiplus::Bitmap bmp(kOcrW, kOcrH, ocrBuf.stride(), PixelFormat32bppARGB, ocrBuf.bgra.data());
        Gdiplus::Graphics g(&bmp);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        Gdiplus::SolidBrush whiteBg(Gdiplus::Color(255, 255, 255, 255));
        g.FillRectangle(&whiteBg, 0, 0, kOcrW, kOcrH);

        Gdiplus::FontFamily fontFam(L"Microsoft YaHei UI");
        Gdiplus::Font ocrFont(&fontFam, 42.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush blackBrush(Gdiplus::Color(255, 0, 0, 0));
        g.DrawString(L"快截测试 Hello 2026", -1, &ocrFont, Gdiplus::PointF(36.0f, 58.0f), &blackBrush);
    }
    forceOpaqueAlpha(ocrBuf);

    qs::OcrResult res = qs::recognizeTextFromImage(ocrBuf, L"zh-Hans-CN");
    if (!res.success && !langs.empty()) {
        res = qs::recognizeTextFromImage(ocrBuf, langs.front().tag);
    }
    std::cout << "  OCR success=" << (res.success ? "true" : "false")
              << " lang=\"" << toUtf8(res.usedLanguageTag) << "\""
              << " text=\"" << toUtf8(res.text) << "\"\n";
    if (!res.errorMessage.empty()) {
        std::cout << "  OCR errorMessage=\"" << toUtf8(res.errorMessage) << "\"\n";
    }

    if (!langs.empty()) {
        QS_CHECK(ctx, res.success);
        const bool hasExpectedToken = (res.text.find(L"Hello") != std::wstring::npos)
                                   || (res.text.find(L"2026") != std::wstring::npos)
                                   || (res.text.find(L"测试") != std::wstring::npos);
        QS_CHECK(ctx, hasExpectedToken);
    } else {
        std::cout << "  [SKIP] No Windows OCR language packs installed on this runner.\n";
    }
}

void test_settings_persistence(TestContext& ctx) {
    std::cout << "[RUN] test_settings_persistence\n";

    const qs::AppSettings defaults{};
    QS_CHECK(ctx, defaults.hotkeyModifiers == MOD_ALT);
    QS_CHECK(ctx, defaults.hotkeyVk == 'P');

    const std::wstring path = qs::TrayApp::settingsFilePath();
    QS_CHECK(ctx, !path.empty());

    const qs::AppSettings s = qs::TrayApp::loadSettings();
    QS_CHECK(ctx, s.hotkeyVk != 0);
}

void run_benchmarks() {
    using Clock = std::chrono::steady_clock;
    auto toMs = [](Clock::duration d) -> double {
        return std::chrono::duration<double, std::milli>(d).count();
    };

    volatile uint64_t sink = 0;
    std::cout << "\n[BENCH] Running QuickSnip hot-path micro-benchmarks...\n";
    std::cout << std::fixed << std::setprecision(3);

    // Prepare 1920x1080 synthetic buffer
    constexpr int kBenchW = 1920;
    constexpr int kBenchH = 1080;
    qs::PixelBuffer benchSrc = qs::PixelBuffer::create(kBenchW, kBenchH);
    for (int y = 0; y < kBenchH; ++y) {
        uint8_t* row = benchSrc.rowPtr(y);
        for (int x = 0; x < kBenchW; ++x) {
            const size_t off = static_cast<size_t>(x) * 4;
            row[off + 0] = static_cast<uint8_t>((x * 3 + y) & 0xFF);
            row[off + 1] = static_cast<uint8_t>((x + y * 5) & 0xFF);
            row[off + 2] = static_cast<uint8_t>((255 - x + y * 2) & 0xFF);
            row[off + 3] = 255;
        }
    }

    // 1. makeDimmedCopy (1920x1080)
    {
        auto warm = qs::makeDimmedCopy(benchSrc, 0.52f);
        sink += warm.bgra[100];

        constexpr int kIters = 30;
        const auto t0 = Clock::now();
        for (int i = 0; i < kIters; ++i) {
            qs::PixelBuffer dimmed = qs::makeDimmedCopy(benchSrc, 0.52f);
            sink += dimmed.bgra[static_cast<size_t>(i * 17) % dimmed.bgra.size()];
        }
        const double totalMs = toMs(Clock::now() - t0);
        std::cout << "  makeDimmedCopy (1920x1080): " << (totalMs / kIters) << " ms/call\n";
    }

    // 2. applyMosaicToBuffer Pixelate & Blur (1920x1080 stroke)
    {
        const qs::RectI fullClip{0, 0, kBenchW, kBenchH};
        qs::PixelBuffer target = benchSrc;

        qs::Annotation pixAnn;
        pixAnn.type = qs::ToolType::Mosaic;
        pixAnn.mosaicMode = qs::MosaicMode::Pixelate;
        pixAnn.thickness = 18;
        pixAnn.points = {{120, 540}, {680, 540}, {1240, 540}, {1800, 540}};

        qs::applyMosaicToBuffer(target, benchSrc, pixAnn, fullClip);
        sink += target.bgra[static_cast<size_t>(540) * target.stride() + 500];

        constexpr int kPixIters = 30;
        const auto t0 = Clock::now();
        for (int i = 0; i < kPixIters; ++i) {
            qs::applyMosaicToBuffer(target, benchSrc, pixAnn, fullClip);
            sink += target.bgra[static_cast<size_t>(540) * target.stride() + static_cast<size_t>(120 + i * 4) * 4];
        }
        const double pixMs = toMs(Clock::now() - t0);
        std::cout << "  applyMosaicToBuffer Pixelate (1920x1080 stroke): " << (pixMs / kPixIters) << " ms/call\n";

        qs::Annotation blurAnn = pixAnn;
        blurAnn.mosaicMode = qs::MosaicMode::Blur;
        qs::applyMosaicToBuffer(target, benchSrc, blurAnn, fullClip);
        sink += target.bgra[static_cast<size_t>(540) * target.stride() + 600];

        constexpr int kBlurIters = 30;
        const auto t1 = Clock::now();
        for (int i = 0; i < kBlurIters; ++i) {
            qs::applyMosaicToBuffer(target, benchSrc, blurAnn, fullClip);
            sink += target.bgra[static_cast<size_t>(540) * target.stride() + static_cast<size_t>(120 + i * 4) * 4];
        }
        const double blurMs = toMs(Clock::now() - t1);
        std::cout << "  applyMosaicToBuffer Blur (1920x1080 stroke): " << (blurMs / kBlurIters) << " ms/call\n";
    }

    // 3. ScrollStitcher::pushFrame avg ms/frame (520x500)
    {
        constexpr int kPageW = 520;
        constexpr int kPageH = 2200;
        constexpr int kViewH = 500;
        constexpr int kStickyH = 40;
        const qs::PixelBuffer webpage = drawSyntheticLongWebpage(kPageW, kPageH, kStickyH);
        const int scrollPositions[] = {0, 160, 370, 510, 695, 890};
        std::vector<qs::PixelBuffer> frames;
        frames.reserve(6);
        for (int sy : scrollPositions) {
            frames.push_back(sliceViewportWithSticky(webpage, sy, kViewH, kStickyH));
        }

        qs::ScrollStitcher stitcher;
        stitcher.reset(24000);
        for (const auto& f : frames) {
            stitcher.pushFrame(f);
        }
        sink += static_cast<uint64_t>(stitcher.stitched().height);

        constexpr int kRounds = 20;
        const auto t0 = Clock::now();
        for (int r = 0; r < kRounds; ++r) {
            stitcher.reset(24000);
            for (const auto& f : frames) {
                auto step = stitcher.pushFrame(f);
                sink += static_cast<uint64_t>(step.offsetY);
            }
        }
        const double totalMs = toMs(Clock::now() - t0);
        const double avgPerFrame = totalMs / static_cast<double>(kRounds * static_cast<int>(frames.size()));
        std::cout << "  ScrollStitcher::pushFrame avg (520x500): " << avgPerFrame << " ms/frame\n";
    }

    // 4. renderOverlayAnnotations (empty & 8 tools)
    {
        qs::PixelBuffer canvas = benchSrc;
        const qs::RectI sel{100, 60, 1820, 1020};
        qs::AnnotationStack emptyStack;

        qs::AnnotationStack fullStack;
        qs::Annotation aRect;
        aRect.type = qs::ToolType::Rect;
        aRect.color = qs::defaultPalette()[0];
        aRect.thickness = 4;
        aRect.start = {200, 140};
        aRect.end = {620, 360};
        fullStack.push(aRect);

        qs::Annotation aEllipse;
        aEllipse.type = qs::ToolType::Ellipse;
        aEllipse.color = qs::defaultPalette()[3];
        aEllipse.thickness = 4;
        aEllipse.start = {660, 140};
        aEllipse.end = {940, 340};
        fullStack.push(aEllipse);

        qs::Annotation aArrow;
        aArrow.type = qs::ToolType::Arrow;
        aArrow.color = qs::defaultPalette()[2];
        aArrow.thickness = 4;
        aArrow.start = {320, 520};
        aArrow.end = {520, 380};
        fullStack.push(aArrow);

        qs::Annotation aBrush;
        aBrush.type = qs::ToolType::Brush;
        aBrush.color = qs::defaultPalette()[4];
        aBrush.thickness = 4;
        aBrush.points = {{180, 460}, {240, 480}, {310, 450}, {380, 490}};
        fullStack.push(aBrush);

        qs::Annotation aHi;
        aHi.type = qs::ToolType::Highlighter;
        aHi.color = qs::defaultPalette()[1];
        aHi.thickness = 4;
        aHi.points = {{200, 620}, {500, 620}, {820, 620}};
        fullStack.push(aHi);

        qs::Annotation aMosaic;
        aMosaic.type = qs::ToolType::Mosaic;
        aMosaic.mosaicMode = qs::MosaicMode::Pixelate;
        aMosaic.thickness = 16;
        aMosaic.points = {{980, 200}, {1140, 200}, {1280, 200}};
        fullStack.push(aMosaic);

        qs::Annotation aText;
        aText.type = qs::ToolType::Text;
        aText.color = qs::defaultPalette()[0];
        aText.fontSize = 22;
        aText.start = {220, 700};
        aText.text = L"QuickSnip性能基准";
        fullStack.push(aText);

        qs::Annotation aStep;
        aStep.type = qs::ToolType::StepNumber;
        aStep.color = qs::defaultPalette()[0];
        aStep.thickness = 4;
        aStep.stepNumber = 1;
        aStep.start = {195, 135};
        fullStack.push(aStep);

        Gdiplus::Bitmap bmp(kBenchW, kBenchH, canvas.stride(), PixelFormat32bppARGB, canvas.bgra.data());
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

        qs::renderOverlayAnnotations(g, benchSrc, sel, emptyStack);
        constexpr int kEmptyIters = 1000;
        const auto t0 = Clock::now();
        for (int i = 0; i < kEmptyIters; ++i) {
            qs::renderOverlayAnnotations(g, benchSrc, sel, emptyStack);
        }
        const double emptyMs = toMs(Clock::now() - t0);
        std::cout << "  renderOverlayAnnotations (empty): " << (emptyMs / kEmptyIters) << " ms/call\n";

        qs::renderOverlayAnnotations(g, benchSrc, sel, fullStack);
        constexpr int kFullIters = 30;
        const auto t1 = Clock::now();
        for (int i = 0; i < kFullIters; ++i) {
            qs::renderOverlayAnnotations(g, benchSrc, sel, fullStack);
            sink += canvas.bgra[static_cast<size_t>(200) * canvas.stride() + 1000 * 4];
        }
        const double fullMs = toMs(Clock::now() - t1);
        std::cout << "  renderOverlayAnnotations (8 tools): " << (fullMs / kFullIters) << " ms/call\n";
    }

    (void)sink;
}

} // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;

    qs::GdiPlusSession gdiSession;
    if (!gdiSession.ok()) {
        std::cerr << "[FATAL] Failed to initialize GDI+ session.\n";
        return 1;
    }

    TestContext ctx;
    ctx.outDir = fs::current_path() / L"test_artifacts";

    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv) {
        for (int i = 1; i + 1 < wargc; ++i) {
            if (std::wstring(wargv[i]) == L"--out-dir") {
                ctx.outDir = fs::path(wargv[i + 1]);
                ctx.hasCustomOutDir = true;
                break;
            }
        }
        LocalFree(wargv);
    }

    test_pixel_buffer_and_gdi_utils(ctx);
    test_annotations_and_visual_render(ctx);
    test_scroll_stitcher(ctx);
    test_window_detector_and_screen_capture(ctx);
    test_ocr_engine(ctx);
    test_settings_persistence(ctx);
    run_benchmarks();

    std::cout << "\nSummary: " << ctx.passed << " passed, " << ctx.failed << " failed.\n";
    return ctx.failed == 0 ? 0 : 1;
}

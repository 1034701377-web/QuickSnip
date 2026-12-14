#include "editor/toolbar.h"
#include "common/gdi_utils.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace qs {

namespace {

int scalePx(int px, float dpiScale) {
    return static_cast<int>(std::lround(static_cast<float>(px) * dpiScale));
}

bool sameColor(const ColorRGBA& a, const ColorRGBA& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

ToolType actionToTool(ToolbarAction action) {
    switch (action) {
    case ToolbarAction::ToolRect:        return ToolType::Rect;
    case ToolbarAction::ToolEllipse:     return ToolType::Ellipse;
    case ToolbarAction::ToolArrow:       return ToolType::Arrow;
    case ToolbarAction::ToolBrush:       return ToolType::Brush;
    case ToolbarAction::ToolHighlighter: return ToolType::Highlighter;
    case ToolbarAction::ToolMosaic:      return ToolType::Mosaic;
    case ToolbarAction::ToolText:        return ToolType::Text;
    case ToolbarAction::ToolStepNumber:  return ToolType::StepNumber;
    default:                             return ToolType::None;
    }
}

ToolbarAction toolToAction(ToolType tool) {
    switch (tool) {
    case ToolType::Rect:        return ToolbarAction::ToolRect;
    case ToolType::Ellipse:     return ToolbarAction::ToolEllipse;
    case ToolType::Arrow:       return ToolbarAction::ToolArrow;
    case ToolType::Brush:       return ToolbarAction::ToolBrush;
    case ToolType::Highlighter: return ToolbarAction::ToolHighlighter;
    case ToolType::Mosaic:      return ToolbarAction::ToolMosaic;
    case ToolType::Text:        return ToolbarAction::ToolText;
    case ToolType::StepNumber:  return ToolbarAction::ToolStepNumber;
    default:                    return ToolbarAction::None;
    }
}

std::unique_ptr<Gdiplus::FontFamily> createToolbarFontFamily() {
    auto fam = std::make_unique<Gdiplus::FontFamily>(L"Microsoft YaHei UI");
    if (fam->IsAvailable()) return fam;
    fam = std::make_unique<Gdiplus::FontFamily>(L"Microsoft YaHei");
    if (fam->IsAvailable()) return fam;
    return std::unique_ptr<Gdiplus::FontFamily>(Gdiplus::FontFamily::GenericSansSerif()->Clone());
}

void drawPanelWithShadow(
    Gdiplus::Graphics& g,
    const RectI& rect,
    float radius,
    float dpiScale) {
    const float x = static_cast<float>(rect.left);
    const float y = static_cast<float>(rect.top);
    const float w = static_cast<float>(rect.width());
    const float h = static_cast<float>(rect.height());

    // Multi-layer soft drop shadow
    struct ShadowLayer { float expand; float offsetY; BYTE alpha; };
    const ShadowLayer layers[3] = {
        {3.5f * dpiScale, 2.5f * dpiScale, 9},
        {2.0f * dpiScale, 1.8f * dpiScale, 16},
        {0.8f * dpiScale, 1.0f * dpiScale, 24}
    };
    for (const auto& sl : layers) {
        Gdiplus::GraphicsPath sp;
        addRoundedRectPath(
            sp,
            x - sl.expand,
            y - sl.expand + sl.offsetY,
            w + sl.expand * 2.0f,
            h + sl.expand * 2.0f,
            radius + sl.expand * 0.6f);
        Gdiplus::SolidBrush sb(Gdiplus::Color(sl.alpha, 15, 23, 42));
        g.FillPath(&sb, &sp);
    }

    // Frosted white panel fill (#FBFBFBEE) and crisp subtle border (#D8DCE3)
    Gdiplus::GraphicsPath bgPath;
    addRoundedRectPath(bgPath, x, y, w, h, radius);
    Gdiplus::SolidBrush bgBrush(Gdiplus::Color(242, 251, 251, 251));
    g.FillPath(&bgBrush, &bgPath);

    Gdiplus::Pen borderPen(Gdiplus::Color(255, 216, 220, 227), 1.0f);
    g.DrawPath(&borderPen, &bgPath);
}

} // namespace

void FloatingToolbar::layout(
    const RectI& selectionRect,
    const RectI& canvasBounds,
    const ToolbarState& state,
    float dpiScale) {
    const float s = std::clamp(dpiScale, 0.75f, 3.5f);

    struct BtnSpec {
        ToolbarAction action;
        const wchar_t* tip;
        bool sep;
    };

    static const BtnSpec kMainSpecs[] = {
        {ToolbarAction::ToolRect,        L"矩形",         false},
        {ToolbarAction::ToolEllipse,     L"椭圆",         false},
        {ToolbarAction::ToolArrow,       L"箭头",         false},
        {ToolbarAction::ToolBrush,       L"画笔",         false},
        {ToolbarAction::ToolHighlighter, L"荧光笔",       false},
        {ToolbarAction::ToolMosaic,      L"马赛克",       false},
        {ToolbarAction::ToolText,        L"文字",         false},
        {ToolbarAction::ToolStepNumber,  L"序号",         false},
        {ToolbarAction::None,            L"",             true},
        {ToolbarAction::Undo,            L"撤销(Ctrl+Z)", false},
        {ToolbarAction::Redo,            L"重做(Ctrl+Y)", false},
        {ToolbarAction::None,            L"",             true},
        {ToolbarAction::ScrollCapture,   L"长截图",       false},
        {ToolbarAction::Ocr,             L"提取文字",     false},
        {ToolbarAction::Pin,             L"贴图",         false},
        {ToolbarAction::Save,            L"保存(Ctrl+S)", false},
        {ToolbarAction::Cancel,          L"取消(Esc)",    false},
        {ToolbarAction::Done,            L"完成(Enter)",  false}
    };

    const int padX = scalePx(6, s);
    const int padY = scalePx(4, s);
    const int btnW = scalePx(32, s);
    const int doneW = scalePx(36, s);
    const int btnH = scalePx(30, s);
    const int btnGap = scalePx(2, s);
    const int sepW = scalePx(9, s);
    const int mainH = padY * 2 + btnH;

    buttons_.clear();
    buttons_.reserve(std::size(kMainSpecs));

    int curX = padX;
    const size_t specCount = std::size(kMainSpecs);
    for (size_t i = 0; i < specCount; ++i) {
        const auto& sp = kMainSpecs[i];
        ButtonItem item;
        item.action = sp.action;
        item.tooltip = sp.tip;
        item.isSeparator = sp.sep;

        if (sp.sep) {
            item.rect = RectI{curX, padY, curX + sepW, padY + btnH};
            curX += sepW;
        } else {
            const int w = (sp.action == ToolbarAction::Done) ? doneW : btnW;
            item.rect = RectI{curX, padY, curX + w, padY + btnH};
            curX += w;
            if (i + 1 < specCount && !kMainSpecs[i + 1].sep) {
                curX += btnGap;
            }
        }
        buttons_.push_back(std::move(item));
    }
    const int mainW = curX + padX;

    // Build sub-bar items in local coordinates (0, 0) first
    subOptions_.clear();
    hasSubBar_ = (state.activeTool != ToolType::None);
    int subW = 0;
    const int subPadX = scalePx(8, s);
    const int subPadY = scalePx(4, s);
    const int subItemH = scalePx(26, s);
    const int subH = subPadY * 2 + subItemH;

    if (hasSubBar_) {
        int sx = subPadX;
        const int itemGap = scalePx(3, s);
        const int groupSepW = scalePx(13, s);

        if (state.activeTool == ToolType::Mosaic) {
            static const wchar_t* kBrushTips[3] = {L"小笔刷", L"中笔刷", L"大笔刷"};
            const int dotW = scalePx(24, s);
            for (int i = 0; i < 3; ++i) {
                SubOption opt;
                opt.kind = SubOption::Kind::Size;
                opt.index = i;
                opt.rect = RectI{sx, subPadY, sx + dotW, subPadY + subItemH};
                opt.tooltip = kBrushTips[i];
                subOptions_.push_back(std::move(opt));
                sx += dotW + (i < 2 ? itemGap : 0);
            }
            sx += groupSepW;

            const int modeW = scalePx(56, s);
            {
                SubOption pix;
                pix.kind = SubOption::Kind::MosaicPixel;
                pix.index = 0;
                pix.rect = RectI{sx, subPadY, sx + modeW, subPadY + subItemH};
                pix.tooltip = L"像素";
                subOptions_.push_back(std::move(pix));
                sx += modeW + scalePx(4, s);
            }
            {
                SubOption blur;
                blur.kind = SubOption::Kind::MosaicBlur;
                blur.index = 1;
                blur.rect = RectI{sx, subPadY, sx + modeW, subPadY + subItemH};
                blur.tooltip = L"模糊";
                subOptions_.push_back(std::move(blur));
                sx += modeW;
            }
        } else {
            const bool isText = (state.activeTool == ToolType::Text);
            static const wchar_t* kStrokeTips[3] = {L"细", L"中", L"粗"};
            static const wchar_t* kFontTips[3] = {L"小号字", L"中号字", L"大号字"};
            const int sizeW = isText ? scalePx(28, s) : scalePx(24, s);

            for (int i = 0; i < 3; ++i) {
                SubOption opt;
                opt.kind = SubOption::Kind::Size;
                opt.index = i;
                opt.rect = RectI{sx, subPadY, sx + sizeW, subPadY + subItemH};
                opt.tooltip = isText ? kFontTips[i] : kStrokeTips[i];
                subOptions_.push_back(std::move(opt));
                sx += sizeW + (i < 2 ? itemGap : 0);
            }
            sx += groupSepW;

            const auto& palette = defaultPalette();
            static const wchar_t* kColorTips[7] = {
                L"红色", L"黄色", L"绿色", L"蓝色", L"紫色", L"白色", L"黑色"
            };
            const int swW = scalePx(22, s);
            for (size_t i = 0; i < palette.size(); ++i) {
                SubOption opt;
                opt.kind = SubOption::Kind::Color;
                opt.index = static_cast<int>(i);
                opt.color = palette[i];
                opt.rect = RectI{sx, subPadY, sx + swW, subPadY + subItemH};
                opt.tooltip = (i < 7) ? kColorTips[i] : L"颜色";
                subOptions_.push_back(std::move(opt));
                sx += swW + (i + 1 < palette.size() ? itemGap : 0);
            }
        }

        subW = sx + subPadX;
    }

    // Smart main bar & sub-bar placement inside canvasBounds
    const int margin = scalePx(6, s);
    const int gap = scalePx(8, s);
    const int subGap = scalePx(6, s);
    const int totalStackH = mainH + (hasSubBar_ ? (subGap + subH) : 0);

    int mainX = selectionRect.right - mainW;
    const int minX = canvasBounds.left + margin;
    const int maxX = std::max(minX, canvasBounds.right - margin - mainW);
    mainX = std::clamp(mainX, minX, maxX);

    int mainY = 0;
    bool subAboveMain = false;

    if (selectionRect.bottom + gap + totalStackH <= canvasBounds.bottom - margin) {
        // Standard position: 8px below bottom-right of selection, sub-bar below main bar
        mainY = selectionRect.bottom + gap;
        subAboveMain = false;
    } else if (selectionRect.top - gap - totalStackH >= canvasBounds.top + margin) {
        // Flip above selection when near bottom edge: main bar right above selection, sub-bar above main bar
        mainY = selectionRect.top - gap - mainH;
        subAboveMain = true;
    } else if (selectionRect.bottom + gap + mainH <= canvasBounds.bottom - margin) {
        // Main bar fits below, sub-bar flips above or stays clamped
        mainY = selectionRect.bottom + gap;
        subAboveMain = true;
    } else {
        // Full-screen or tall selection: place inside bottom-right of selection
        mainY = std::min(selectionRect.bottom, canvasBounds.bottom) - margin - mainH;
        mainY = std::max(canvasBounds.top + margin, mainY);
        subAboveMain = true;
    }

    mainRect_ = RectI{mainX, mainY, mainX + mainW, mainY + mainH};
    for (auto& b : buttons_) {
        b.rect.left += mainX;
        b.rect.right += mainX;
        b.rect.top += mainY;
        b.rect.bottom += mainY;
    }

    if (hasSubBar_) {
        // Anchor sub-bar horizontally toward active tool button
        const ToolbarAction activeAct = toolToAction(state.activeTool);
        int anchorCenterX = mainRect_.left + subW / 2;
        for (const auto& b : buttons_) {
            if (!b.isSeparator && b.action == activeAct) {
                anchorCenterX = (b.rect.left + b.rect.right) / 2;
                break;
            }
        }

        int subX = anchorCenterX - subW / 2;
        subX = std::max(mainRect_.left, std::min(subX, mainRect_.right - subW));
        const int maxSubX = std::max(minX, canvasBounds.right - margin - subW);
        subX = std::clamp(subX, minX, maxSubX);

        int subY = subAboveMain ? (mainRect_.top - subGap - subH) : (mainRect_.bottom + subGap);
        if (subY < canvasBounds.top + margin) {
            subY = std::min(canvasBounds.bottom - margin - subH, mainRect_.bottom + subGap);
        }

        subRect_ = RectI{subX, subY, subX + subW, subY + subH};
        for (auto& opt : subOptions_) {
            opt.rect.left += subX;
            opt.rect.right += subX;
            opt.rect.top += subY;
            opt.rect.bottom += subY;
        }
    } else {
        subRect_ = RectI{};
    }

    if (hoverBtnIdx_ >= static_cast<int>(buttons_.size())) {
        hoverBtnIdx_ = -1;
    }
    if (!hasSubBar_ || hoverSubIdx_ >= static_cast<int>(subOptions_.size())) {
        hoverSubIdx_ = -1;
    }
}

void FloatingToolbar::render(
    Gdiplus::Graphics& g,
    const ToolbarState& state,
    float dpiScale) const {
    if (mainRect_.empty()) return;

    const float s = std::clamp(dpiScale, 0.75f, 3.5f);
    const Gdiplus::SmoothingMode prevSmooth = g.GetSmoothingMode();
    const Gdiplus::TextRenderingHint prevHint = g.GetTextRenderingHint();
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

    const float panelRadius = 8.0f * s;
    const float itemRadius = 5.0f * s;
    const Gdiplus::Color wechatGreen(255, 7, 193, 96);

    // 1. Main floating bar
    drawPanelWithShadow(g, mainRect_, panelRadius, s);

    for (size_t i = 0; i < buttons_.size(); ++i) {
        const auto& btn = buttons_[i];
        if (btn.isSeparator) {
            const float sx = (btn.rect.left + btn.rect.right) * 0.5f;
            const float sy0 = btn.rect.top + 6.0f * s;
            const float sy1 = btn.rect.bottom - 6.0f * s;
            Gdiplus::Pen sepPen(Gdiplus::Color(255, 222, 226, 232), 1.0f);
            g.DrawLine(&sepPen, sx, sy0, sx, sy1);
            continue;
        }

        const ToolType btnTool = actionToTool(btn.action);
        const bool isActive = (btnTool != ToolType::None && btnTool == state.activeTool);
        const bool isHovered = (static_cast<int>(i) == hoverBtnIdx_);
        const bool isDisabled =
            (btn.action == ToolbarAction::Undo && !state.canUndo) ||
            (btn.action == ToolbarAction::Redo && !state.canRedo);

        const float bx = static_cast<float>(btn.rect.left);
        const float by = static_cast<float>(btn.rect.top);
        const float bw = static_cast<float>(btn.rect.width());
        const float bh = static_cast<float>(btn.rect.height());

        if (btn.action == ToolbarAction::Done) {
            Gdiplus::GraphicsPath bp;
            addRoundedRectPath(bp, bx + 1.0f * s, by + 1.0f * s, bw - 2.0f * s, bh - 2.0f * s, itemRadius);
            Gdiplus::SolidBrush fill(isHovered ? Gdiplus::Color(255, 7, 193, 96) : Gdiplus::Color(36, 7, 193, 96));
            g.FillPath(&fill, &bp);
            const Gdiplus::Color iconCol = isHovered ? Gdiplus::Color(255, 255, 255, 255) : wechatGreen;
            drawIcon(g, btn.action, btn.rect, iconCol, true);
            continue;
        }

        if (isActive) {
            Gdiplus::GraphicsPath bp;
            addRoundedRectPath(bp, bx, by, bw, bh, itemRadius);
            Gdiplus::SolidBrush fill(Gdiplus::Color(38, 7, 193, 96));
            g.FillPath(&fill, &bp);
        } else if (isHovered && !isDisabled) {
            Gdiplus::GraphicsPath bp;
            addRoundedRectPath(bp, bx, by, bw, bh, itemRadius);
            const Gdiplus::Color hoverFill = (btn.action == ToolbarAction::Cancel)
                ? Gdiplus::Color(255, 253, 234, 232)
                : Gdiplus::Color(255, 236, 239, 244);
            Gdiplus::SolidBrush fill(hoverFill);
            g.FillPath(&fill, &bp);
        }

        Gdiplus::Color iconCol(255, 48, 52, 58);
        if (isDisabled) {
            iconCol = Gdiplus::Color(255, 188, 193, 200);
        } else if (isActive) {
            iconCol = wechatGreen;
        } else if (btn.action == ToolbarAction::Cancel) {
            iconCol = isHovered ? Gdiplus::Color(255, 217, 48, 37) : Gdiplus::Color(255, 95, 99, 104);
        }

        drawIcon(g, btn.action, btn.rect, iconCol, isActive);
    }

    // 2. Property sub-bar when a drawing tool is active
    auto fontFamily = createToolbarFontFamily();

    if (hasSubBar_ && !subRect_.empty()) {
        drawPanelWithShadow(g, subRect_, 7.0f * s, s);

        // Draw subtle caret pointing toward active tool button
        const ToolbarAction activeAct = toolToAction(state.activeTool);
        for (const auto& b : buttons_) {
            if (!b.isSeparator && b.action == activeAct) {
                const float cx = std::clamp(
                    (b.rect.left + b.rect.right) * 0.5f,
                    subRect_.left + 12.0f * s,
                    subRect_.right - 12.0f * s);
                const float cw = 5.0f * s;
                const float ch = 4.5f * s;
                Gdiplus::PointF tri[3];
                if (subRect_.top > mainRect_.bottom) {
                    const float baseY = static_cast<float>(subRect_.top) + 0.5f;
                    tri[0] = Gdiplus::PointF(cx - cw, baseY);
                    tri[1] = Gdiplus::PointF(cx, baseY - ch);
                    tri[2] = Gdiplus::PointF(cx + cw, baseY);
                } else {
                    const float baseY = static_cast<float>(subRect_.bottom) - 0.5f;
                    tri[0] = Gdiplus::PointF(cx - cw, baseY);
                    tri[1] = Gdiplus::PointF(cx, baseY + ch);
                    tri[2] = Gdiplus::PointF(cx + cw, baseY);
                }
                Gdiplus::SolidBrush caretFill(Gdiplus::Color(242, 251, 251, 251));
                g.FillPolygon(&caretFill, tri, 3);
                Gdiplus::Pen caretPen(Gdiplus::Color(255, 216, 220, 227), 1.0f);
                g.DrawLine(&caretPen, tri[0], tri[1]);
                g.DrawLine(&caretPen, tri[1], tri[2]);
                break;
            }
        }

        // Draw vertical divider between size options and color/mode options
        if (subOptions_.size() > 3) {
            const float sepX = (subOptions_[2].rect.right + subOptions_[3].rect.left) * 0.5f;
            Gdiplus::Pen sepPen(Gdiplus::Color(255, 222, 226, 232), 1.0f);
            g.DrawLine(
                &sepPen,
                sepX,
                subRect_.top + 7.0f * s,
                sepX,
                subRect_.bottom - 7.0f * s);
        }

        Gdiplus::Font labelFont(fontFamily.get(), 11.5f * s, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::Font labelBoldFont(fontFamily.get(), 11.5f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::StringFormat centerFmt;
        centerFmt.SetAlignment(Gdiplus::StringAlignmentCenter);
        centerFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);

        for (size_t i = 0; i < subOptions_.size(); ++i) {
            const auto& opt = subOptions_[i];
            const bool isHovered = (static_cast<int>(i) == hoverSubIdx_);
            const float ox = static_cast<float>(opt.rect.left);
            const float oy = static_cast<float>(opt.rect.top);
            const float ow = static_cast<float>(opt.rect.width());
            const float oh = static_cast<float>(opt.rect.height());
            const float ocx = ox + ow * 0.5f;
            const float ocy = oy + oh * 0.5f;

            if (opt.kind == SubOption::Kind::Size) {
                const bool isTextTool = (state.activeTool == ToolType::Text);
                const int activeIdx = isTextTool ? state.fontSizeIndex : state.strokeIndex;
                const bool selected = (opt.index == activeIdx);

                if (selected || isHovered) {
                    Gdiplus::GraphicsPath hp;
                    addRoundedRectPath(hp, ox, oy, ow, oh, 4.5f * s);
                    Gdiplus::SolidBrush hb(selected ? Gdiplus::Color(36, 7, 193, 96) : Gdiplus::Color(255, 236, 239, 244));
                    g.FillPath(&hb, &hp);
                }

                if (isTextTool) {
                    static const wchar_t* kSizeChars[3] = {L"小", L"中", L"大"};
                    const wchar_t* txt = kSizeChars[std::clamp(opt.index, 0, 2)];
                    Gdiplus::SolidBrush tb(selected ? wechatGreen : Gdiplus::Color(255, 58, 62, 68));
                    Gdiplus::RectF rf(ox, oy + 0.5f * s, ow, oh);
                    g.DrawString(txt, 1, selected ? &labelBoldFont : &labelFont, rf, &centerFmt, &tb);
                } else {
                    static const float kDotRadii[3] = {2.5f, 4.3f, 6.4f};
                    const float r = kDotRadii[std::clamp(opt.index, 0, 2)] * s;
                    Gdiplus::SolidBrush db(selected ? wechatGreen : Gdiplus::Color(255, 118, 124, 133));
                    g.FillEllipse(&db, ocx - r, ocy - r, r * 2.0f, r * 2.0f);
                }
            } else if (opt.kind == SubOption::Kind::Color) {
                const bool selected = sameColor(opt.color, state.activeColor);
                const float sw = (selected ? 16.5f : (isHovered ? 15.5f : 14.5f)) * s;
                const float sr = 3.5f * s;

                if (selected) {
                    Gdiplus::GraphicsPath ringPath;
                    const float outer = sw + 4.5f * s;
                    addRoundedRectPath(ringPath, ocx - outer * 0.5f, ocy - outer * 0.5f, outer, outer, sr + 1.5f * s);
                    Gdiplus::Pen ringPen(wechatGreen, 1.6f * s);
                    g.DrawPath(&ringPen, &ringPath);
                }

                Gdiplus::GraphicsPath cp;
                addRoundedRectPath(cp, ocx - sw * 0.5f, ocy - sw * 0.5f, sw, sw, sr);
                Gdiplus::SolidBrush cb(toGdiColor(opt.color));
                g.FillPath(&cb, &cp);

                Gdiplus::Pen borderPen(Gdiplus::Color(115, 130, 136, 145), 1.0f);
                g.DrawPath(&borderPen, &cp);
            } else if (opt.kind == SubOption::Kind::MosaicPixel || opt.kind == SubOption::Kind::MosaicBlur) {
                const bool isPixel = (opt.kind == SubOption::Kind::MosaicPixel);
                const bool selected = isPixel
                    ? (state.mosaicMode == MosaicMode::Pixelate)
                    : (state.mosaicMode == MosaicMode::Blur);

                Gdiplus::GraphicsPath mp;
                addRoundedRectPath(mp, ox, oy, ow, oh, 4.5f * s);
                if (selected) {
                    Gdiplus::SolidBrush mb(Gdiplus::Color(36, 7, 193, 96));
                    g.FillPath(&mb, &mp);
                    Gdiplus::Pen mpen(Gdiplus::Color(150, 7, 193, 96), 1.0f);
                    g.DrawPath(&mpen, &mp);
                } else if (isHovered) {
                    Gdiplus::SolidBrush mb(Gdiplus::Color(255, 236, 239, 244));
                    g.FillPath(&mb, &mp);
                }

                const Gdiplus::Color fg = selected ? wechatGreen : Gdiplus::Color(255, 58, 62, 68);
                const float iconLeft = ox + 6.0f * s;
                const float iconSize = 11.0f * s;
                const float iconTop = ocy - iconSize * 0.5f;

                if (isPixel) {
                    // Mini 2x2 pixel checkerboard icon
                    const float cell = iconSize * 0.5f;
                    Gdiplus::SolidBrush fb(fg);
                    Gdiplus::Pen fp(fg, 1.0f);
                    g.DrawRectangle(&fp, iconLeft, iconTop, iconSize, iconSize);
                    g.FillRectangle(&fb, iconLeft, iconTop, cell, cell);
                    g.FillRectangle(&fb, iconLeft + cell, iconTop + cell, cell, cell);
                } else {
                    // Mini concentric soft blur circles icon
                    Gdiplus::Pen outerP(Gdiplus::Color(115, fg.GetR(), fg.GetG(), fg.GetB()), 1.2f * s);
                    g.DrawEllipse(&outerP, iconLeft, iconTop, iconSize, iconSize);
                    Gdiplus::SolidBrush innerB(Gdiplus::Color(200, fg.GetR(), fg.GetG(), fg.GetB()));
                    const float ir = iconSize * 0.27f;
                    g.FillEllipse(&innerB, iconLeft + iconSize * 0.5f - ir, iconTop + iconSize * 0.5f - ir, ir * 2.0f, ir * 2.0f);
                }

                const wchar_t* modeText = isPixel ? L"像素" : L"模糊";
                Gdiplus::SolidBrush tb(fg);
                Gdiplus::RectF tr(iconLeft + iconSize + 2.0f * s, oy + 0.5f * s, ow - (iconSize + 8.0f * s), oh);
                g.DrawString(modeText, 2, selected ? &labelBoldFont : &labelFont, tr, &centerFmt, &tb);
            }
        }
    }

    // 3. Crisp dark pill hover tooltip (#202124EE)
    const std::wstring* tipText = nullptr;
    RectI anchorRect{};
    bool fromSubBar = false;

    if (hoverSubIdx_ >= 0 && hoverSubIdx_ < static_cast<int>(subOptions_.size())) {
        tipText = &subOptions_[static_cast<size_t>(hoverSubIdx_)].tooltip;
        anchorRect = subOptions_[static_cast<size_t>(hoverSubIdx_)].rect;
        fromSubBar = true;
    } else if (hoverBtnIdx_ >= 0 && hoverBtnIdx_ < static_cast<int>(buttons_.size())) {
        const auto& btn = buttons_[static_cast<size_t>(hoverBtnIdx_)];
        if (!btn.isSeparator && !btn.tooltip.empty()) {
            tipText = &btn.tooltip;
            anchorRect = btn.rect;
            fromSubBar = false;
        }
    }

    if (tipText && !tipText->empty()) {
        Gdiplus::Font tipFont(fontFamily.get(), 12.0f * s, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::StringFormat measureFmt(Gdiplus::StringFormat::GenericTypographic());
        Gdiplus::RectF measured;
        g.MeasureString(
            tipText->c_str(),
            static_cast<INT>(tipText->size()),
            &tipFont,
            Gdiplus::PointF(0.0f, 0.0f),
            &measureFmt,
            &measured);

        const float pillW = measured.Width + 16.0f * s;
        const float pillH = std::max(24.0f * s, measured.Height + 9.0f * s);
        float pillX = (anchorRect.left + anchorRect.right) * 0.5f - pillW * 0.5f;
        pillX = std::max(4.0f * s, pillX);

        float pillY = 0.0f;
        const bool subIsBelow = hasSubBar_ && (subRect_.top > mainRect_.bottom);
        if (fromSubBar && subIsBelow) {
            pillY = static_cast<float>(subRect_.bottom) + 6.0f * s;
        } else if (!fromSubBar && hasSubBar_ && !subIsBelow) {
            pillY = static_cast<float>(mainRect_.bottom) + 6.0f * s;
        } else {
            pillY = static_cast<float>(anchorRect.top) - pillH - 7.0f * s;
            if (pillY < 4.0f * s) {
                pillY = static_cast<float>(anchorRect.bottom) + 7.0f * s;
            }
        }

        Gdiplus::GraphicsPath pillPath;
        addRoundedRectPath(pillPath, pillX, pillY, pillW, pillH, 5.0f * s);
        Gdiplus::SolidBrush pillBrush(Gdiplus::Color(238, 32, 33, 36));
        g.FillPath(&pillBrush, &pillPath);

        Gdiplus::StringFormat drawFmt;
        drawFmt.SetAlignment(Gdiplus::StringAlignmentCenter);
        drawFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        Gdiplus::SolidBrush whiteBrush(Gdiplus::Color(255, 255, 255, 255));
        Gdiplus::RectF pillBox(pillX, pillY + 0.5f * s, pillW, pillH);
        g.DrawString(
            tipText->c_str(),
            static_cast<INT>(tipText->size()),
            &tipFont,
            pillBox,
            &drawFmt,
            &whiteBrush);
    }

    g.SetTextRenderingHint(prevHint);
    g.SetSmoothingMode(prevSmooth);
}

bool FloatingToolbar::onMouseMove(int x, int y) {
    int newBtn = -1;
    if (mainRect_.contains(x, y)) {
        for (size_t i = 0; i < buttons_.size(); ++i) {
            if (!buttons_[i].isSeparator && buttons_[i].rect.contains(x, y)) {
                newBtn = static_cast<int>(i);
                break;
            }
        }
    }

    int newSub = -1;
    if (hasSubBar_ && subRect_.contains(x, y)) {
        for (size_t i = 0; i < subOptions_.size(); ++i) {
            if (subOptions_[i].rect.contains(x, y)) {
                newSub = static_cast<int>(i);
                break;
            }
        }
    }

    const bool changed = (newBtn != hoverBtnIdx_) || (newSub != hoverSubIdx_);
    hoverBtnIdx_ = newBtn;
    hoverSubIdx_ = newSub;
    return changed;
}

bool FloatingToolbar::onClick(int x, int y, ToolbarState& state, ToolbarAction& outAction) const {
    outAction = ToolbarAction::None;

    if (mainRect_.contains(x, y)) {
        for (const auto& btn : buttons_) {
            if (!btn.isSeparator && btn.rect.contains(x, y)) {
                if ((btn.action == ToolbarAction::Undo && !state.canUndo) ||
                    (btn.action == ToolbarAction::Redo && !state.canRedo)) {
                    return true;
                }
                outAction = btn.action;
                return true;
            }
        }
        return true;
    }

    if (hasSubBar_ && subRect_.contains(x, y)) {
        for (const auto& opt : subOptions_) {
            if (opt.rect.contains(x, y)) {
                switch (opt.kind) {
                case SubOption::Kind::Size:
                    if (state.activeTool == ToolType::Text) {
                        state.fontSizeIndex = opt.index;
                    } else {
                        state.strokeIndex = opt.index;
                    }
                    break;
                case SubOption::Kind::Color:
                    state.activeColor = opt.color;
                    break;
                case SubOption::Kind::MosaicPixel:
                    state.mosaicMode = MosaicMode::Pixelate;
                    break;
                case SubOption::Kind::MosaicBlur:
                    state.mosaicMode = MosaicMode::Blur;
                    break;
                }
                return true;
            }
        }
        return true;
    }

    return false;
}

bool FloatingToolbar::contains(int x, int y) const {
    return mainRect_.contains(x, y) || (hasSubBar_ && subRect_.contains(x, y));
}

void FloatingToolbar::drawIcon(
    Gdiplus::Graphics& g,
    ToolbarAction action,
    const RectI& r,
    const Gdiplus::Color& col,
    bool active) {
    (void)active;

    const float cx = (r.left + r.right) * 0.5f;
    const float cy = (r.top + r.bottom) * 0.5f;
    const float s = static_cast<float>(std::min(r.width(), r.height())) / 30.0f;
    const float sw = std::max(1.4f, 1.65f * s);

    Gdiplus::Pen pen(col, sw);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    Gdiplus::SolidBrush brush(col);

    switch (action) {
    case ToolbarAction::ToolRect: {
        Gdiplus::GraphicsPath p;
        addRoundedRectPath(p, cx - 7.0f * s, cy - 5.5f * s, 14.0f * s, 11.0f * s, 1.8f * s);
        g.DrawPath(&pen, &p);
        break;
    }

    case ToolbarAction::ToolEllipse: {
        g.DrawEllipse(&pen, cx - 7.5f * s, cy - 5.8f * s, 15.0f * s, 11.6f * s);
        break;
    }

    case ToolbarAction::ToolArrow: {
        // Crisp diagonal tapered WeChat arrow
        const float sx = cx - 6.0f * s;
        const float sy = cy + 6.0f * s;
        const float ex = cx + 6.5f * s;
        const float ey = cy - 6.5f * s;
        const float dx = ex - sx;
        const float dy = ey - sy;
        const float len = std::hypot(dx, dy);
        const float ux = dx / len;
        const float uy = dy / len;
        const float px = -uy;
        const float py = ux;

        const float headLen = 7.8f * s;
        const float headW = 4.2f * s;
        const float tailW = 0.7f * s;
        const float neckW = 1.65f * s;
        const float barbD = len - headLen;
        const float neckD = len - headLen * 0.74f;

        Gdiplus::PointF poly[7] = {
            Gdiplus::PointF(sx + px * tailW, sy + py * tailW),
            Gdiplus::PointF(sx + ux * neckD + px * neckW, sy + uy * neckD + py * neckW),
            Gdiplus::PointF(sx + ux * barbD + px * headW, sy + uy * barbD + py * headW),
            Gdiplus::PointF(ex, ey),
            Gdiplus::PointF(sx + ux * barbD - px * headW, sy + uy * barbD - py * headW),
            Gdiplus::PointF(sx + ux * neckD - px * neckW, sy + uy * neckD - py * neckW),
            Gdiplus::PointF(sx - px * tailW, sy - py * tailW)
        };
        g.FillPolygon(&brush, poly, 7);
        break;
    }

    case ToolbarAction::ToolBrush: {
        // Angled pencil + subtle curved stroke
        Gdiplus::PointF body[5] = {
            Gdiplus::PointF(cx - 5.8f * s, cy + 4.8f * s),
            Gdiplus::PointF(cx - 4.8f * s, cy + 0.8f * s),
            Gdiplus::PointF(cx + 2.8f * s, cy - 6.8f * s),
            Gdiplus::PointF(cx + 5.8f * s, cy - 3.8f * s),
            Gdiplus::PointF(cx - 1.8f * s, cy + 3.8f * s)
        };
        g.DrawPolygon(&pen, body, 5);
        g.DrawLine(&pen, cx + 1.0f * s, cy - 5.0f * s, cx + 4.0f * s, cy - 2.0f * s);
        g.DrawLine(&pen, cx - 6.2f * s, cy + 6.6f * s, cx + 5.8f * s, cy + 6.6f * s);
        break;
    }

    case ToolbarAction::ToolHighlighter: {
        // Semi-transparent wide highlighter swatch underneath angled marker tip
        Gdiplus::GraphicsPath band;
        addRoundedRectPath(band, cx - 6.8f * s, cy + 3.4f * s, 13.6f * s, 3.8f * s, 1.6f * s);
        Gdiplus::SolidBrush hiBrush(Gdiplus::Color(115, col.GetR(), col.GetG(), col.GetB()));
        g.FillPath(&hiBrush, &band);

        Gdiplus::PointF body[4] = {
            Gdiplus::PointF(cx - 3.2f * s, cy + 1.2f * s),
            Gdiplus::PointF(cx + 2.4f * s, cy - 6.6f * s),
            Gdiplus::PointF(cx + 6.2f * s, cy - 3.6f * s),
            Gdiplus::PointF(cx + 0.6f * s, cy + 3.0f * s)
        };
        g.DrawPolygon(&pen, body, 4);
        g.DrawLine(&pen, cx - 4.4f * s, cy + 2.8f * s, cx - 1.0f * s, cy + 2.8f * s);
        break;
    }

    case ToolbarAction::ToolMosaic: {
        // 3x3 checkerboard grid inside rounded square frame
        const float box = 13.2f * s;
        const float x0 = cx - box * 0.5f;
        const float y0 = cy - box * 0.5f;
        const float cell = box / 3.0f;

        Gdiplus::Pen thinPen(col, std::max(1.1f, 1.25f * s));
        g.DrawRectangle(&thinPen, x0, y0, box, box);
        for (int row = 0; row < 3; ++row) {
            for (int c = 0; c < 3; ++c) {
                if ((row + c) % 2 == 0) {
                    g.FillRectangle(&brush, x0 + c * cell, y0 + row * cell, cell, cell);
                }
            }
        }
        break;
    }

    case ToolbarAction::ToolText: {
        // Crisp serif capital T
        Gdiplus::Pen boldPen(col, std::max(1.6f, 1.9f * s));
        boldPen.SetStartCap(Gdiplus::LineCapRound);
        boldPen.SetEndCap(Gdiplus::LineCapRound);

        g.DrawLine(&boldPen, cx - 6.0f * s, cy - 6.0f * s, cx + 6.0f * s, cy - 6.0f * s);
        g.DrawLine(&pen, cx - 6.0f * s, cy - 6.0f * s, cx - 6.0f * s, cy - 3.8f * s);
        g.DrawLine(&pen, cx + 6.0f * s, cy - 6.0f * s, cx + 6.0f * s, cy - 3.8f * s);
        g.DrawLine(&boldPen, cx, cy - 6.0f * s, cx, cy + 6.2f * s);
        g.DrawLine(&pen, cx - 2.8f * s, cy + 6.2f * s, cx + 2.8f * s, cy + 6.2f * s);
        break;
    }

    case ToolbarAction::ToolStepNumber: {
        // Circle + bold centered vector "1"
        const float rad = 7.2f * s;
        g.DrawEllipse(&pen, cx - rad, cy - rad, rad * 2.0f, rad * 2.0f);
        g.DrawLine(&pen, cx - 1.9f * s, cy - 2.2f * s, cx + 0.3f * s, cy - 4.0f * s);
        g.DrawLine(&pen, cx + 0.3f * s, cy - 4.0f * s, cx + 0.3f * s, cy + 3.8f * s);
        g.DrawLine(&pen, cx - 2.0f * s, cy + 3.8f * s, cx + 2.5f * s, cy + 3.8f * s);
        break;
    }

    case ToolbarAction::Undo: {
        // Counter-clockwise curved back arrow
        Gdiplus::GraphicsPath arcPath;
        arcPath.AddLine(cx - 5.8f * s, cy - 2.2f * s, cx + 1.4f * s, cy - 2.2f * s);
        arcPath.AddArc(cx - 2.4f * s, cy - 2.2f * s, 8.2f * s, 8.2f * s, 270.0f, 180.0f);
        arcPath.AddLine(cx + 1.7f * s, cy + 6.0f * s, cx - 2.8f * s, cy + 6.0f * s);
        g.DrawPath(&pen, &arcPath);

        g.DrawLine(&pen, cx - 2.4f * s, cy - 5.4f * s, cx - 6.0f * s, cy - 2.2f * s);
        g.DrawLine(&pen, cx - 2.4f * s, cy + 1.0f * s, cx - 6.0f * s, cy - 2.2f * s);
        break;
    }

    case ToolbarAction::Redo: {
        // Clockwise curved forward arrow
        Gdiplus::GraphicsPath arcPath;
        arcPath.AddLine(cx + 5.8f * s, cy - 2.2f * s, cx - 1.4f * s, cy - 2.2f * s);
        arcPath.AddArc(cx - 5.8f * s, cy - 2.2f * s, 8.2f * s, 8.2f * s, 270.0f, -180.0f);
        arcPath.AddLine(cx - 1.7f * s, cy + 6.0f * s, cx + 2.8f * s, cy + 6.0f * s);
        g.DrawPath(&pen, &arcPath);

        g.DrawLine(&pen, cx + 2.4f * s, cy - 5.4f * s, cx + 6.0f * s, cy - 2.2f * s);
        g.DrawLine(&pen, cx + 2.4f * s, cy + 1.0f * s, cx + 6.0f * s, cy - 2.2f * s);
        break;
    }

    case ToolbarAction::ScrollCapture: {
        // Top & bottom viewfinder brackets + central downward scroll arrow
        const float l = cx - 5.6f * s;
        const float rr = cx + 5.6f * s;
        const float t = cy - 6.8f * s;
        const float b = cy + 6.8f * s;
        g.DrawLine(&pen, l, t + 3.2f * s, l, t);
        g.DrawLine(&pen, l, t, rr, t);
        g.DrawLine(&pen, rr, t, rr, t + 3.2f * s);

        g.DrawLine(&pen, l, b - 3.2f * s, l, b);
        g.DrawLine(&pen, l, b, rr, b);
        g.DrawLine(&pen, rr, b, rr, b - 3.2f * s);

        g.DrawLine(&pen, cx, cy - 4.0f * s, cx, cy + 3.8f * s);
        g.DrawLine(&pen, cx - 2.8f * s, cy + 1.1f * s, cx, cy + 4.0f * s);
        g.DrawLine(&pen, cx + 2.8f * s, cy + 1.1f * s, cx, cy + 4.0f * s);
        break;
    }

    case ToolbarAction::Ocr: {
        // 4 corner scan brackets surrounding capital "A"
        const float d = 6.8f * s;
        const float arm = 2.8f * s;
        // Top-left
        g.DrawLine(&pen, cx - d, cy - d + arm, cx - d, cy - d);
        g.DrawLine(&pen, cx - d, cy - d, cx - d + arm, cy - d);
        // Top-right
        g.DrawLine(&pen, cx + d - arm, cy - d, cx + d, cy - d);
        g.DrawLine(&pen, cx + d, cy - d, cx + d, cy - d + arm);
        // Bottom-left
        g.DrawLine(&pen, cx - d, cy + d - arm, cx - d, cy + d);
        g.DrawLine(&pen, cx - d, cy + d, cx - d + arm, cy + d);
        // Bottom-right
        g.DrawLine(&pen, cx + d - arm, cy + d, cx + d, cy + d);
        g.DrawLine(&pen, cx + d, cy + d, cx + d, cy + d - arm);

        // Inner "A"
        Gdiplus::Pen aPen(col, std::max(1.3f, 1.5f * s));
        aPen.SetStartCap(Gdiplus::LineCapRound);
        aPen.SetEndCap(Gdiplus::LineCapRound);
        aPen.SetLineJoin(Gdiplus::LineJoinRound);
        g.DrawLine(&aPen, cx - 3.2f * s, cy + 3.8f * s, cx, cy - 3.8f * s);
        g.DrawLine(&aPen, cx, cy - 3.8f * s, cx + 3.2f * s, cy + 3.8f * s);
        g.DrawLine(&aPen, cx - 2.0f * s, cy + 1.3f * s, cx + 2.0f * s, cy + 1.3f * s);
        break;
    }

    case ToolbarAction::Pin: {
        // Angled pushpin / thumbtack
        g.DrawLine(&pen, cx + 1.0f * s, cy - 6.6f * s, cx + 6.6f * s, cy - 1.0f * s);
        Gdiplus::PointF pinBody[4] = {
            Gdiplus::PointF(cx + 1.8f * s, cy - 5.8f * s),
            Gdiplus::PointF(cx - 1.4f * s, cy - 1.6f * s),
            Gdiplus::PointF(cx + 1.6f * s, cy + 1.4f * s),
            Gdiplus::PointF(cx + 5.8f * s, cy - 1.8f * s)
        };
        g.DrawPolygon(&pen, pinBody, 4);
        g.DrawLine(&pen, cx - 3.8f * s, cy - 2.6f * s, cx + 2.6f * s, cy + 3.8f * s);
        g.DrawLine(&pen, cx - 0.8f * s, cy + 0.8f * s, cx - 6.0f * s, cy + 6.0f * s);
        break;
    }

    case ToolbarAction::Save: {
        // Chamfered save diskette icon
        const float hs = 6.5f * s;
        Gdiplus::PointF outer[5] = {
            Gdiplus::PointF(cx - hs, cy - hs),
            Gdiplus::PointF(cx + hs - 2.8f * s, cy - hs),
            Gdiplus::PointF(cx + hs, cy - hs + 2.8f * s),
            Gdiplus::PointF(cx + hs, cy + hs),
            Gdiplus::PointF(cx - hs, cy + hs)
        };
        g.DrawPolygon(&pen, outer, 5);

        Gdiplus::Pen innerPen(col, std::max(1.2f, 1.35f * s));
        g.DrawRectangle(&innerPen, cx - 3.6f * s, cy - hs, 6.2f * s, 4.2f * s);
        g.DrawRectangle(&innerPen, cx - 4.0f * s, cy + 1.0f * s, 8.0f * s, 5.5f * s);
        break;
    }

    case ToolbarAction::Cancel: {
        const float d = 5.4f * s;
        Gdiplus::Pen xPen(col, std::max(1.6f, 1.85f * s));
        xPen.SetStartCap(Gdiplus::LineCapRound);
        xPen.SetEndCap(Gdiplus::LineCapRound);
        g.DrawLine(&xPen, cx - d, cy - d, cx + d, cy + d);
        g.DrawLine(&xPen, cx + d, cy - d, cx - d, cy + d);
        break;
    }

    case ToolbarAction::Done: {
        Gdiplus::Pen checkPen(col, std::max(1.9f, 2.2f * s));
        checkPen.SetStartCap(Gdiplus::LineCapRound);
        checkPen.SetEndCap(Gdiplus::LineCapRound);
        checkPen.SetLineJoin(Gdiplus::LineJoinRound);
        Gdiplus::PointF pts[3] = {
            Gdiplus::PointF(cx - 6.2f * s, cy + 0.4f * s),
            Gdiplus::PointF(cx - 1.6f * s, cy + 5.0f * s),
            Gdiplus::PointF(cx + 6.6f * s, cy - 4.5f * s)
        };
        g.DrawLines(&checkPen, pts, 3);
        break;
    }

    default:
        break;
    }
}

} // namespace qs

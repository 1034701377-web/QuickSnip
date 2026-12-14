#include "editor/annotations.h"
#include "common/gdi_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace qs {

namespace {

void stampCircleMask(
    std::vector<uint8_t>& mask,
    int maskW,
    int maskH,
    int maskOriginX,
    int maskOriginY,
    int cx,
    int cy,
    int radius) {
    const int r2 = radius * radius;
    const int y0 = std::max(maskOriginY, cy - radius);
    const int y1 = std::min(maskOriginY + maskH - 1, cy + radius);
    const int xMin = maskOriginX;
    const int xMax = maskOriginX + maskW - 1;

    for (int y = y0; y <= y1; ++y) {
        const int dy = y - cy;
        const int rem = r2 - dy * dy;
        if (rem < 0) continue;
        int dxMax = static_cast<int>(std::sqrt(static_cast<double>(rem)));
        while ((dxMax + 1) * (dxMax + 1) <= rem) ++dxMax;
        while (dxMax * dxMax > rem) --dxMax;

        const int x0 = std::max(xMin, cx - dxMax);
        const int x1 = std::min(xMax, cx + dxMax);
        if (x1 >= x0) {
            uint8_t* row = mask.data() + static_cast<size_t>(y - maskOriginY) * static_cast<size_t>(maskW);
            std::memset(row + (x0 - maskOriginX), 1, static_cast<size_t>(x1 - x0 + 1));
        }
    }
}

void stampSegmentMask(
    std::vector<uint8_t>& mask,
    int maskW,
    int maskH,
    int maskOriginX,
    int maskOriginY,
    PointI a,
    PointI b,
    int radius) {
    const int dx = b.x - a.x;
    const int dy = b.y - a.y;
    const double dist = std::hypot(static_cast<double>(dx), static_cast<double>(dy));
    const double stepLen = std::max(1.0, static_cast<double>(radius) * 0.25);
    const int steps = std::max(1, static_cast<int>(std::ceil(dist / stepLen)));

    for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        const int px = static_cast<int>(std::lround(static_cast<double>(a.x) + static_cast<double>(dx) * t));
        const int py = static_cast<int>(std::lround(static_cast<double>(a.y) + static_cast<double>(dy) * t));
        stampCircleMask(mask, maskW, maskH, maskOriginX, maskOriginY, px, py, radius);
    }
}

void boxBlurPassH(
    const uint8_t* src,
    uint8_t* dst,
    int w,
    int h,
    int radius) {
    const int kernel = radius * 2 + 1;
    constexpr uint32_t kShift = 20;
    const uint32_t invKernel = ((1u << kShift) + static_cast<uint32_t>(kernel) - 1u) / static_cast<uint32_t>(kernel);
    constexpr uint32_t kHalfRound = 1u << (kShift - 1);
    const size_t stride = static_cast<size_t>(w) * 4;

    for (int y = 0; y < h; ++y) {
        const uint8_t* sRow = src + static_cast<size_t>(y) * stride;
        uint8_t* dRow = dst + static_cast<size_t>(y) * stride;

        int32_t sumB = 0;
        int32_t sumG = 0;
        int32_t sumR = 0;
        for (int k = -radius; k <= radius; ++k) {
            const int sx = std::clamp(k, 0, w - 1);
            const uint8_t* p = sRow + static_cast<size_t>(sx) * 4;
            sumB += p[0];
            sumG += p[1];
            sumR += p[2];
        }

        if (w > kernel) {
            const int interiorEnd = w - radius - 1;
            int x = 0;
            for (; x < radius; ++x) {
                uint8_t* out = dRow + static_cast<size_t>(x) * 4;
                out[0] = static_cast<uint8_t>((static_cast<uint32_t>(sumB) * invKernel + kHalfRound) >> kShift);
                out[1] = static_cast<uint8_t>((static_cast<uint32_t>(sumG) * invKernel + kHalfRound) >> kShift);
                out[2] = static_cast<uint8_t>((static_cast<uint32_t>(sumR) * invKernel + kHalfRound) >> kShift);

                const uint8_t* pIn = sRow + static_cast<size_t>(x + radius + 1) * 4;
                sumB += static_cast<int32_t>(pIn[0]) - static_cast<int32_t>(sRow[0]);
                sumG += static_cast<int32_t>(pIn[1]) - static_cast<int32_t>(sRow[1]);
                sumR += static_cast<int32_t>(pIn[2]) - static_cast<int32_t>(sRow[2]);
            }
            for (; x < interiorEnd; ++x) {
                uint8_t* out = dRow + static_cast<size_t>(x) * 4;
                out[0] = static_cast<uint8_t>((static_cast<uint32_t>(sumB) * invKernel + kHalfRound) >> kShift);
                out[1] = static_cast<uint8_t>((static_cast<uint32_t>(sumG) * invKernel + kHalfRound) >> kShift);
                out[2] = static_cast<uint8_t>((static_cast<uint32_t>(sumR) * invKernel + kHalfRound) >> kShift);

                const uint8_t* pOut = sRow + static_cast<size_t>(x - radius) * 4;
                const uint8_t* pIn = sRow + static_cast<size_t>(x + radius + 1) * 4;
                sumB += static_cast<int32_t>(pIn[0]) - static_cast<int32_t>(pOut[0]);
                sumG += static_cast<int32_t>(pIn[1]) - static_cast<int32_t>(pOut[1]);
                sumR += static_cast<int32_t>(pIn[2]) - static_cast<int32_t>(pOut[2]);
            }
            const uint8_t* pLast = sRow + static_cast<size_t>(w - 1) * 4;
            for (; x < w; ++x) {
                uint8_t* out = dRow + static_cast<size_t>(x) * 4;
                out[0] = static_cast<uint8_t>((static_cast<uint32_t>(sumB) * invKernel + kHalfRound) >> kShift);
                out[1] = static_cast<uint8_t>((static_cast<uint32_t>(sumG) * invKernel + kHalfRound) >> kShift);
                out[2] = static_cast<uint8_t>((static_cast<uint32_t>(sumR) * invKernel + kHalfRound) >> kShift);

                const uint8_t* pOut = sRow + static_cast<size_t>(x - radius) * 4;
                sumB += static_cast<int32_t>(pLast[0]) - static_cast<int32_t>(pOut[0]);
                sumG += static_cast<int32_t>(pLast[1]) - static_cast<int32_t>(pOut[1]);
                sumR += static_cast<int32_t>(pLast[2]) - static_cast<int32_t>(pOut[2]);
            }
        } else {
            for (int x = 0; x < w; ++x) {
                uint8_t* out = dRow + static_cast<size_t>(x) * 4;
                out[0] = static_cast<uint8_t>((static_cast<uint32_t>(sumB) * invKernel + kHalfRound) >> kShift);
                out[1] = static_cast<uint8_t>((static_cast<uint32_t>(sumG) * invKernel + kHalfRound) >> kShift);
                out[2] = static_cast<uint8_t>((static_cast<uint32_t>(sumR) * invKernel + kHalfRound) >> kShift);

                const int outIdx = std::clamp(x - radius, 0, w - 1);
                const int inIdx = std::clamp(x + radius + 1, 0, w - 1);
                const uint8_t* pOut = sRow + static_cast<size_t>(outIdx) * 4;
                const uint8_t* pIn = sRow + static_cast<size_t>(inIdx) * 4;
                sumB += static_cast<int32_t>(pIn[0]) - static_cast<int32_t>(pOut[0]);
                sumG += static_cast<int32_t>(pIn[1]) - static_cast<int32_t>(pOut[1]);
                sumR += static_cast<int32_t>(pIn[2]) - static_cast<int32_t>(pOut[2]);
            }
        }
    }
}

void boxBlurPassV(
    const uint8_t* src,
    uint8_t* dst,
    int w,
    int h,
    int radius,
    std::vector<int32_t>& colSums) {
    const int kernel = radius * 2 + 1;
    constexpr uint32_t kShift = 20;
    const uint32_t invKernel = ((1u << kShift) + static_cast<uint32_t>(kernel) - 1u) / static_cast<uint32_t>(kernel);
    constexpr uint32_t kHalfRound = 1u << (kShift - 1);
    const size_t stride = static_cast<size_t>(w) * 4;

    colSums.resize(static_cast<size_t>(w) * 3);
    int32_t* sums = colSums.data();

    const int32_t topWeight = radius + 1;
    for (int x = 0; x < w; ++x) {
        const uint8_t* p = src + static_cast<size_t>(x) * 4;
        sums[x * 3 + 0] = static_cast<int32_t>(p[0]) * topWeight;
        sums[x * 3 + 1] = static_cast<int32_t>(p[1]) * topWeight;
        sums[x * 3 + 2] = static_cast<int32_t>(p[2]) * topWeight;
    }
    for (int k = 1; k <= radius; ++k) {
        const int sy = std::min(k, h - 1);
        const uint8_t* sRow = src + static_cast<size_t>(sy) * stride;
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = sRow + static_cast<size_t>(x) * 4;
            sums[x * 3 + 0] += p[0];
            sums[x * 3 + 1] += p[1];
            sums[x * 3 + 2] += p[2];
        }
    }

    for (int y = 0; y < h; ++y) {
        uint8_t* dRow = dst + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; ++x) {
            uint8_t* out = dRow + static_cast<size_t>(x) * 4;
            out[0] = static_cast<uint8_t>((static_cast<uint32_t>(sums[x * 3 + 0]) * invKernel + kHalfRound) >> kShift);
            out[1] = static_cast<uint8_t>((static_cast<uint32_t>(sums[x * 3 + 1]) * invKernel + kHalfRound) >> kShift);
            out[2] = static_cast<uint8_t>((static_cast<uint32_t>(sums[x * 3 + 2]) * invKernel + kHalfRound) >> kShift);
        }

        if (y + 1 < h) {
            const int outY = std::max(0, y - radius);
            const int inY = std::min(h - 1, y + radius + 1);
            const uint8_t* rOut = src + static_cast<size_t>(outY) * stride;
            const uint8_t* rIn = src + static_cast<size_t>(inY) * stride;
            for (int x = 0; x < w; ++x) {
                const size_t pxOff = static_cast<size_t>(x) * 4;
                sums[x * 3 + 0] += static_cast<int32_t>(rIn[pxOff + 0]) - static_cast<int32_t>(rOut[pxOff + 0]);
                sums[x * 3 + 1] += static_cast<int32_t>(rIn[pxOff + 1]) - static_cast<int32_t>(rOut[pxOff + 1]);
                sums[x * 3 + 2] += static_cast<int32_t>(rIn[pxOff + 2]) - static_cast<int32_t>(rOut[pxOff + 2]);
            }
        }
    }
}

RectI computeMosaicStrokeBounds(const Annotation& ann) {
    const int radius = (ann.thickness >= 10) ? ann.thickness : std::max(10, ann.thickness * 4);
    constexpr int kBlurPad = 12;
    const int expand = radius + ((ann.mosaicMode == MosaicMode::Blur) ? kBlurPad : 0);

    int minX = 0;
    int maxX = 0;
    int minY = 0;
    int maxY = 0;
    if (!ann.points.empty()) {
        minX = maxX = ann.points[0].x;
        minY = maxY = ann.points[0].y;
        for (const auto& p : ann.points) {
            minX = std::min(minX, p.x);
            maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
    } else {
        minX = std::min(ann.start.x, ann.end.x);
        maxX = std::max(ann.start.x, ann.end.x);
        minY = std::min(ann.start.y, ann.end.y);
        maxY = std::max(ann.start.y, ann.end.y);
    }

    return RectI{
        minX - expand,
        minY - expand,
        maxX + expand + 1,
        maxY + expand + 1
    };
}

std::vector<PointI> extractStrokePoints(const Annotation& ann, int offsetX, int offsetY) {
    std::vector<PointI> pts;
    if (!ann.points.empty()) {
        pts.reserve(ann.points.size());
        for (const auto& p : ann.points) {
            PointI tp{p.x - offsetX, p.y - offsetY};
            if (pts.empty() || pts.back().x != tp.x || pts.back().y != tp.y) {
                pts.push_back(tp);
            }
        }
    } else {
        PointI s{ann.start.x - offsetX, ann.start.y - offsetY};
        PointI e{ann.end.x - offsetX, ann.end.y - offsetY};
        pts.push_back(s);
        if (s.x != e.x || s.y != e.y) {
            pts.push_back(e);
        }
    }
    return pts;
}

void buildSmoothStrokePath(const std::vector<PointI>& pts, Gdiplus::GraphicsPath& path) {
    if (pts.size() < 2) return;
    if (pts.size() == 2) {
        path.AddLine(
            static_cast<float>(pts[0].x), static_cast<float>(pts[0].y),
            static_cast<float>(pts[1].x), static_cast<float>(pts[1].y));
        return;
    }

    Gdiplus::PointF p0(static_cast<float>(pts[0].x), static_cast<float>(pts[0].y));
    Gdiplus::PointF p1(static_cast<float>(pts[1].x), static_cast<float>(pts[1].y));
    Gdiplus::PointF mid01((p0.X + p1.X) * 0.5f, (p0.Y + p1.Y) * 0.5f);
    path.AddLine(p0, mid01);

    Gdiplus::PointF prevMid = mid01;
    for (size_t i = 1; i + 1 < pts.size(); ++i) {
        Gdiplus::PointF curr(static_cast<float>(pts[i].x), static_cast<float>(pts[i].y));
        Gdiplus::PointF next(static_cast<float>(pts[i + 1].x), static_cast<float>(pts[i + 1].y));
        Gdiplus::PointF nextMid((curr.X + next.X) * 0.5f, (curr.Y + next.Y) * 0.5f);

        Gdiplus::PointF c1(
            prevMid.X + (2.0f / 3.0f) * (curr.X - prevMid.X),
            prevMid.Y + (2.0f / 3.0f) * (curr.Y - prevMid.Y));
        Gdiplus::PointF c2(
            nextMid.X + (2.0f / 3.0f) * (curr.X - nextMid.X),
            nextMid.Y + (2.0f / 3.0f) * (curr.Y - nextMid.Y));
        path.AddBezier(prevMid, c1, c2, nextMid);
        prevMid = nextMid;
    }

    Gdiplus::PointF last(static_cast<float>(pts.back().x), static_cast<float>(pts.back().y));
    path.AddLine(prevMid, last);
}

std::unique_ptr<Gdiplus::FontFamily> createUiFontFamily() {
    auto fam = std::make_unique<Gdiplus::FontFamily>(L"Microsoft YaHei UI");
    if (fam->IsAvailable()) return fam;
    fam = std::make_unique<Gdiplus::FontFamily>(L"Microsoft YaHei");
    if (fam->IsAvailable()) return fam;
    return std::unique_ptr<Gdiplus::FontFamily>(Gdiplus::FontFamily::GenericSansSerif()->Clone());
}

Annotation translateAnnotation(const Annotation& ann, int offsetX, int offsetY) {
    Annotation out = ann;
    out.start.x -= offsetX;
    out.start.y -= offsetY;
    out.end.x -= offsetX;
    out.end.y -= offsetY;
    for (auto& pt : out.points) {
        pt.x -= offsetX;
        pt.y -= offsetY;
    }
    return out;
}

constexpr int kMosaicBlockSize = 10;

int floorDivPositive(int a, int b) {
    int q = a / b;
    int r = a % b;
    if (r < 0) {
        --q;
    }
    return q;
}

void applyMosaicToBufferWithGridOrigin(
    PixelBuffer& target,
    const PixelBuffer& sourceClean,
    const Annotation& ann,
    const RectI& clipRect,
    int gridOriginX,
    int gridOriginY) {
    if (!target.valid() || !sourceClean.valid()) return;
    if (target.width != sourceClean.width || target.height != sourceClean.height) return;

    const int clipL = std::max(0, clipRect.left);
    const int clipT = std::max(0, clipRect.top);
    const int clipR = std::min(target.width, clipRect.right);
    const int clipB = std::min(target.height, clipRect.bottom);
    if (clipR <= clipL || clipB <= clipT) return;

    std::vector<PointI> pts = extractStrokePoints(ann, 0, 0);
    if (pts.empty()) return;

    const int radius = (ann.thickness >= 10) ? ann.thickness : std::max(10, ann.thickness * 4);

    int minX = pts[0].x;
    int maxX = pts[0].x;
    int minY = pts[0].y;
    int maxY = pts[0].y;
    for (const auto& p : pts) {
        minX = std::min(minX, p.x);
        maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
    }

    const int bx0 = std::max(clipL, minX - radius);
    const int by0 = std::max(clipT, minY - radius);
    const int bx1 = std::min(clipR, maxX + radius + 1);
    const int by1 = std::min(clipB, maxY + radius + 1);
    if (bx1 <= bx0 || by1 <= by0) return;

    const int maskW = bx1 - bx0;
    const int maskH = by1 - by0;
    std::vector<uint8_t> mask(static_cast<size_t>(maskW) * static_cast<size_t>(maskH), 0);

    if (pts.size() == 1) {
        stampCircleMask(mask, maskW, maskH, bx0, by0, pts[0].x, pts[0].y, radius);
    } else {
        for (size_t i = 0; i + 1 < pts.size(); ++i) {
            stampSegmentMask(mask, maskW, maskH, bx0, by0, pts[i], pts[i + 1], radius);
        }
    }

    if (ann.mosaicMode == MosaicMode::Pixelate) {
        const int firstBlockX = floorDivPositive(bx0 - gridOriginX, kMosaicBlockSize);
        const int lastBlockX = floorDivPositive(bx1 - 1 - gridOriginX, kMosaicBlockSize);
        const int firstBlockY = floorDivPositive(by0 - gridOriginY, kMosaicBlockSize);
        const int lastBlockY = floorDivPositive(by1 - 1 - gridOriginY, kMosaicBlockSize);

        for (int gby = firstBlockY; gby <= lastBlockY; ++gby) {
            const int py0 = std::max(clipT, gridOriginY + gby * kMosaicBlockSize);
            const int py1 = std::min(clipB, gridOriginY + (gby + 1) * kMosaicBlockSize);
            if (py1 <= py0) continue;
            const int my0 = std::max(by0, py0);
            const int my1 = std::min(by1, py1);

            for (int gbx = firstBlockX; gbx <= lastBlockX; ++gbx) {
                const int px0 = std::max(clipL, gridOriginX + gbx * kMosaicBlockSize);
                const int px1 = std::min(clipR, gridOriginX + (gbx + 1) * kMosaicBlockSize);
                if (px1 <= px0) continue;
                const int mx0 = std::max(bx0, px0);
                const int mx1 = std::min(bx1, px1);

                bool anyMasked = false;
                for (int y = my0; y < my1 && !anyMasked; ++y) {
                    const uint8_t* mRow = mask.data() + static_cast<size_t>(y - by0) * static_cast<size_t>(maskW);
                    for (int x = mx0; x < mx1; ++x) {
                        if (mRow[x - bx0]) {
                            anyMasked = true;
                            break;
                        }
                    }
                }
                if (!anyMasked) continue;

                uint32_t sumB = 0;
                uint32_t sumG = 0;
                uint32_t sumR = 0;
                const uint32_t count = static_cast<uint32_t>(py1 - py0) * static_cast<uint32_t>(px1 - px0);
                if (count == 0) continue;

                for (int y = py0; y < py1; ++y) {
                    const uint8_t* p = sourceClean.rowPtr(y) + static_cast<size_t>(px0) * 4;
                    const uint8_t* pEnd = p + static_cast<size_t>(px1 - px0) * 4;
                    for (; p < pEnd; p += 4) {
                        sumB += p[0];
                        sumG += p[1];
                        sumR += p[2];
                    }
                }

                const uint32_t half = count / 2;
                const uint8_t avgB = static_cast<uint8_t>((sumB + half) / count);
                const uint8_t avgG = static_cast<uint8_t>((sumG + half) / count);
                const uint8_t avgR = static_cast<uint8_t>((sumR + half) / count);

                for (int y = my0; y < my1; ++y) {
                    const uint8_t* mRow = mask.data() + static_cast<size_t>(y - by0) * static_cast<size_t>(maskW);
                    uint8_t* dRow = target.rowPtr(y);
                    for (int x = mx0; x < mx1; ++x) {
                        if (mRow[x - bx0]) {
                            uint8_t* dst = dRow + static_cast<size_t>(x) * 4;
                            dst[0] = avgB;
                            dst[1] = avgG;
                            dst[2] = avgR;
                            dst[3] = 255;
                        }
                    }
                }
            }
        }
    } else {
        constexpr int kBlurRadius = 6;
        const int pad = kBlurRadius * 2;
        const int sx0 = std::max(clipL, bx0 - pad);
        const int sy0 = std::max(clipT, by0 - pad);
        const int sx1 = std::min(clipR, bx1 + pad);
        const int sy1 = std::min(clipB, by1 + pad);
        const int sw = sx1 - sx0;
        const int sh = sy1 - sy0;
        if (sw <= 0 || sh <= 0) return;

        const size_t subBytes = static_cast<size_t>(sw) * static_cast<size_t>(sh) * 4;
        std::vector<uint8_t> bufA(subBytes);
        std::vector<uint8_t> bufB(subBytes);
        std::vector<int32_t> colSums;

        const size_t copyBytes = static_cast<size_t>(sw) * 4;
        for (int y = 0; y < sh; ++y) {
            const uint8_t* srcRow = sourceClean.rowPtr(sy0 + y) + static_cast<size_t>(sx0) * 4;
            uint8_t* dstRow = bufA.data() + static_cast<size_t>(y) * copyBytes;
            std::memcpy(dstRow, srcRow, copyBytes);
        }

        // Row-major O(1)-per-pixel sliding-window two-pass separable box blur inside tight ROI
        boxBlurPassH(bufA.data(), bufB.data(), sw, sh, kBlurRadius);
        boxBlurPassV(bufB.data(), bufA.data(), sw, sh, kBlurRadius, colSums);
        boxBlurPassH(bufA.data(), bufB.data(), sw, sh, kBlurRadius);
        boxBlurPassV(bufB.data(), bufA.data(), sw, sh, kBlurRadius, colSums);

        for (int y = by0; y < by1; ++y) {
            const uint8_t* mRow = mask.data() + static_cast<size_t>(y - by0) * static_cast<size_t>(maskW);
            const uint8_t* bRow = bufA.data() + static_cast<size_t>(y - sy0) * copyBytes;
            uint8_t* dRow = target.rowPtr(y);
            for (int x = bx0; x < bx1; ++x) {
                if (mRow[x - bx0]) {
                    const uint8_t* sp = bRow + static_cast<size_t>(x - sx0) * 4;
                    uint8_t* dp = dRow + static_cast<size_t>(x) * 4;
                    dp[0] = sp[0];
                    dp[1] = sp[1];
                    dp[2] = sp[2];
                    dp[3] = 255;
                }
            }
        }
    }
}

} // namespace

void AnnotationStack::clear() {
    items_.clear();
    redo_.clear();
    hasActive_ = false;
    active_ = Annotation{};
}

void AnnotationStack::push(Annotation ann) {
    items_.push_back(std::move(ann));
    redo_.clear();
}

void AnnotationStack::undo() {
    if (!items_.empty()) {
        redo_.push_back(std::move(items_.back()));
        items_.pop_back();
    }
}

void AnnotationStack::redo() {
    if (!redo_.empty()) {
        items_.push_back(std::move(redo_.back()));
        redo_.pop_back();
    }
}

int AnnotationStack::nextStepNumber() const {
    int count = 0;
    for (const auto& item : items_) {
        if (item.type == ToolType::StepNumber) {
            ++count;
        }
    }
    return count + 1;
}

void AnnotationStack::setActive(const Annotation* ann) {
    if (!ann) {
        clearActive();
        return;
    }
    if (hasActive_ &&
        active_.type == ann->type &&
        !ann->points.empty() &&
        active_.points.size() + 1 == ann->points.size() &&
        active_.start.x == ann->start.x &&
        active_.start.y == ann->start.y) {
        active_.end = ann->end;
        active_.points.push_back(ann->points.back());
        return;
    }
    active_ = *ann;
    hasActive_ = true;
}

void AnnotationStack::clearActive() {
    hasActive_ = false;
    active_.points.clear();
    active_.text.clear();
}

void applyMosaicToBuffer(
    PixelBuffer& target,
    const PixelBuffer& sourceClean,
    const Annotation& ann,
    const RectI& clipRect) {
    applyMosaicToBufferWithGridOrigin(
        target,
        sourceClean,
        ann,
        clipRect,
        std::max(0, clipRect.left),
        std::max(0, clipRect.top));
}

void renderVectorAnnotation(Gdiplus::Graphics& g, const Annotation& ann, int offsetX, int offsetY) {
    if (ann.type == ToolType::None || ann.type == ToolType::Mosaic) return;

    const Gdiplus::SmoothingMode prevSmooth = g.GetSmoothingMode();
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const float strokeW = static_cast<float>(std::max(1, ann.thickness));
    const Gdiplus::Color col = toGdiColor(ann.color);

    switch (ann.type) {
    case ToolType::Rect: {
        const int x1 = ann.start.x - offsetX;
        const int y1 = ann.start.y - offsetY;
        const int x2 = ann.end.x - offsetX;
        const int y2 = ann.end.y - offsetY;
        const int left = std::min(x1, x2);
        const int top = std::min(y1, y2);
        const int w = std::abs(x2 - x1);
        const int h = std::abs(y2 - y1);
        if (w == 0 && h == 0) break;

        Gdiplus::Pen pen(col, strokeW);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        if (w == 0 || h == 0) {
            g.DrawLine(&pen, static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2));
        } else {
            g.DrawRectangle(&pen, static_cast<float>(left), static_cast<float>(top), static_cast<float>(w), static_cast<float>(h));
        }
        break;
    }

    case ToolType::Ellipse: {
        const int x1 = ann.start.x - offsetX;
        const int y1 = ann.start.y - offsetY;
        const int x2 = ann.end.x - offsetX;
        const int y2 = ann.end.y - offsetY;
        const int left = std::min(x1, x2);
        const int top = std::min(y1, y2);
        const int w = std::abs(x2 - x1);
        const int h = std::abs(y2 - y1);
        if (w == 0 && h == 0) break;

        Gdiplus::Pen pen(col, strokeW);
        if (w == 0 || h == 0) {
            g.DrawLine(&pen, static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2));
        } else {
            g.DrawEllipse(&pen, static_cast<float>(left), static_cast<float>(top), static_cast<float>(w), static_cast<float>(h));
        }
        break;
    }

    case ToolType::Arrow: {
        const float sx = static_cast<float>(ann.start.x - offsetX);
        const float sy = static_cast<float>(ann.start.y - offsetY);
        const float ex = static_cast<float>(ann.end.x - offsetX);
        const float ey = static_cast<float>(ann.end.y - offsetY);
        const float dx = ex - sx;
        const float dy = ey - sy;
        const float len = std::hypot(dx, dy);
        if (len < 2.0f) break;

        const float ux = dx / len;
        const float uy = dy / len;
        const float px = -uy;
        const float py = ux;

        const float t = static_cast<float>(std::max(2, ann.thickness));
        const float headLen = std::min(len * 0.65f, std::max(12.0f, t * 4.2f + 6.0f));
        const float headHalfW = headLen * 0.46f;
        const float tailHalfW = std::max(0.9f, t * 0.22f);
        const float neckHalfW = std::min(headHalfW * 0.45f, std::max(1.8f, t * 0.72f));

        const float barbDist = len - headLen;
        const float neckDist = len - headLen * 0.78f;

        Gdiplus::PointF poly[7] = {
            Gdiplus::PointF(sx + px * tailHalfW, sy + py * tailHalfW),
            Gdiplus::PointF(sx + ux * neckDist + px * neckHalfW, sy + uy * neckDist + py * neckHalfW),
            Gdiplus::PointF(sx + ux * barbDist + px * headHalfW, sy + uy * barbDist + py * headHalfW),
            Gdiplus::PointF(ex, ey),
            Gdiplus::PointF(sx + ux * barbDist - px * headHalfW, sy + uy * barbDist - py * headHalfW),
            Gdiplus::PointF(sx + ux * neckDist - px * neckHalfW, sy + uy * neckDist - py * neckHalfW),
            Gdiplus::PointF(sx - px * tailHalfW, sy - py * tailHalfW)
        };

        Gdiplus::SolidBrush brush(col);
        g.FillPolygon(&brush, poly, 7);
        g.FillEllipse(&brush, sx - tailHalfW, sy - tailHalfW, tailHalfW * 2.0f, tailHalfW * 2.0f);
        break;
    }

    case ToolType::Brush: {
        std::vector<PointI> pts = extractStrokePoints(ann, offsetX, offsetY);
        if (pts.empty()) break;

        if (pts.size() == 1) {
            Gdiplus::SolidBrush brush(col);
            g.FillEllipse(
                &brush,
                static_cast<float>(pts[0].x) - strokeW * 0.5f,
                static_cast<float>(pts[0].y) - strokeW * 0.5f,
                strokeW,
                strokeW);
        } else {
            Gdiplus::Pen pen(col, strokeW);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            pen.SetLineJoin(Gdiplus::LineJoinRound);

            Gdiplus::GraphicsPath path;
            buildSmoothStrokePath(pts, path);
            g.DrawPath(&pen, &path);
        }
        break;
    }

    case ToolType::Highlighter: {
        std::vector<PointI> pts = extractStrokePoints(ann, offsetX, offsetY);
        if (pts.empty()) break;

        const BYTE alpha = (ann.color.a < 255) ? ann.color.a : 105;
        const Gdiplus::Color hiCol(alpha, ann.color.r, ann.color.g, ann.color.b);
        const float hiW = static_cast<float>(std::max(8, ann.thickness * 4));

        if (pts.size() == 1) {
            Gdiplus::SolidBrush brush(hiCol);
            g.FillEllipse(
                &brush,
                static_cast<float>(pts[0].x) - hiW * 0.5f,
                static_cast<float>(pts[0].y) - hiW * 0.5f,
                hiW,
                hiW);
        } else {
            Gdiplus::Pen pen(hiCol, hiW);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            pen.SetLineJoin(Gdiplus::LineJoinRound);

            Gdiplus::GraphicsPath path;
            buildSmoothStrokePath(pts, path);
            g.DrawPath(&pen, &path);
        }
        break;
    }

    case ToolType::Text: {
        if (ann.text.empty()) break;

        std::wstring normalized;
        normalized.reserve(ann.text.size());
        for (size_t i = 0; i < ann.text.size(); ++i) {
            if (ann.text[i] == L'\r') {
                if (i + 1 < ann.text.size() && ann.text[i + 1] == L'\n') {
                    continue;
                }
                normalized.push_back(L'\n');
            } else {
                normalized.push_back(ann.text[i]);
            }
        }
        if (normalized.empty()) break;

        auto family = createUiFontFamily();
        const float pxSize = static_cast<float>(std::max(10, ann.fontSize));
        Gdiplus::Font font(family.get(), pxSize, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

        Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
        fmt.SetFormatFlags(fmt.GetFormatFlags() | Gdiplus::StringFormatFlagsMeasureTrailingSpaces);

        const float tx = static_cast<float>(ann.start.x - offsetX);
        const float ty = static_cast<float>(ann.start.y - offsetY);

        const Gdiplus::TextRenderingHint prevHint = g.GetTextRenderingHint();
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        const int lum = (static_cast<int>(ann.color.r) * 299 +
                         static_cast<int>(ann.color.g) * 587 +
                         static_cast<int>(ann.color.b) * 114) / 1000;
        const Gdiplus::Color shadowCol = (lum < 65)
            ? Gdiplus::Color(150, 255, 255, 255)
            : Gdiplus::Color(145, 0, 0, 0);

        Gdiplus::SolidBrush shadowBrush(shadowCol);
        Gdiplus::PointF shadowPos(tx + 1.2f, ty + 1.2f);
        g.DrawString(normalized.c_str(), static_cast<INT>(normalized.size()), &font, shadowPos, &fmt, &shadowBrush);

        Gdiplus::SolidBrush textBrush(col);
        Gdiplus::PointF textPos(tx, ty);
        g.DrawString(normalized.c_str(), static_cast<INT>(normalized.size()), &font, textPos, &fmt, &textBrush);

        g.SetTextRenderingHint(prevHint);
        break;
    }

    case ToolType::StepNumber: {
        const float cx = static_cast<float>(ann.start.x - offsetX);
        const float cy = static_cast<float>(ann.start.y - offsetY);
        const int num = std::max(1, ann.stepNumber);
        const std::wstring label = std::to_wstring(num);

        const float baseR = 12.0f + static_cast<float>(std::clamp(ann.thickness, 1, 10)) * 0.8f;
        const float radius = (num >= 100) ? (baseR + 3.0f) : baseR;

        Gdiplus::SolidBrush shadowBrush(Gdiplus::Color(65, 0, 0, 0));
        g.FillEllipse(&shadowBrush, cx - radius, cy - radius + 1.5f, radius * 2.0f, radius * 2.0f);

        Gdiplus::SolidBrush fillBrush(col);
        g.FillEllipse(&fillBrush, cx - radius, cy - radius, radius * 2.0f, radius * 2.0f);

        const bool isLightFill = (ann.color.r > 235 && ann.color.g > 235 && ann.color.b > 235);
        const Gdiplus::Color fgCol = isLightFill
            ? Gdiplus::Color(255, 32, 33, 36)
            : Gdiplus::Color(255, 255, 255, 255);

        Gdiplus::Pen ringPen(fgCol, 2.0f);
        g.DrawEllipse(&ringPen, cx - radius, cy - radius, radius * 2.0f, radius * 2.0f);

        auto family = createUiFontFamily();
        const float fontScale = (num >= 100) ? 0.88f : ((num >= 10) ? 1.04f : 1.22f);
        Gdiplus::Font font(family.get(), radius * fontScale, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);

        Gdiplus::StringFormat fmt;
        fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
        fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);

        const Gdiplus::TextRenderingHint prevHint = g.GetTextRenderingHint();
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        Gdiplus::SolidBrush fgBrush(fgCol);
        Gdiplus::RectF box(cx - radius, cy - radius + 0.5f, radius * 2.0f, radius * 2.0f);
        g.DrawString(label.c_str(), static_cast<INT>(label.size()), &font, box, &fmt, &fgBrush);

        g.SetTextRenderingHint(prevHint);
        break;
    }

    default:
        break;
    }

    g.SetSmoothingMode(prevSmooth);
}

PixelBuffer renderFinalAnnotatedImage(
    const PixelBuffer& fullCleanBuffer,
    const RectI& selectionRect,
    const AnnotationStack& stack) {
    PixelBuffer out = fullCleanBuffer.crop(selectionRect);
    if (!out.valid()) return out;

    const int offsetX = std::max(0, selectionRect.left);
    const int offsetY = std::max(0, selectionRect.top);
    const RectI localClip{0, 0, out.width, out.height};

    bool hasMosaic = false;
    for (const auto& item : stack.items()) {
        if (item.type == ToolType::Mosaic) {
            hasMosaic = true;
            break;
        }
    }
    if (!hasMosaic && stack.active() && stack.active()->type == ToolType::Mosaic) {
        hasMosaic = true;
    }

    PixelBuffer cleanCrop;
    if (hasMosaic) {
        cleanCrop = out;
    }

    auto renderOne = [&](const Annotation& item, Gdiplus::Bitmap& bmp) {
        if (item.type == ToolType::Mosaic) {
            Annotation localAnn = translateAnnotation(item, offsetX, offsetY);
            applyMosaicToBufferWithGridOrigin(out, cleanCrop, localAnn, localClip, 0, 0);
        } else if (item.type != ToolType::None) {
            Gdiplus::Graphics g(&bmp);
            renderVectorAnnotation(g, item, offsetX, offsetY);
            g.Flush(Gdiplus::FlushIntentionSync);
        }
    };

    Gdiplus::Bitmap bmp(
        out.width,
        out.height,
        out.stride(),
        PixelFormat32bppARGB,
        out.bgra.data());

    for (const auto& item : stack.items()) {
        renderOne(item, bmp);
    }
    if (stack.active()) {
        renderOne(*stack.active(), bmp);
    }

    // Ensure opaque alpha across all output pixels
    for (size_t i = 3; i < out.bgra.size(); i += 4) {
        out.bgra[i] = 255;
    }

    return out;
}

void renderOverlayAnnotations(
    Gdiplus::Graphics& g,
    const PixelBuffer& fullCleanBuffer,
    const RectI& selectionRect,
    const AnnotationStack& stack) {
    if (selectionRect.empty()) return;
    const auto& items = stack.items();
    const Annotation* activeAnn = stack.active();
    if (items.empty() && activeAnn == nullptr) return;

    const int itemCount = static_cast<int>(items.size());
    int lastMosaicIdx = -1;
    bool hasAnyVector = false;
    bool hasVectorBeforeLastMosaic = false;
    RectI mosaicUnion{0, 0, 0, 0};
    bool firstMosaic = true;

    auto inspectItem = [&](const Annotation& item, int idx) {
        if (item.type == ToolType::Mosaic) {
            lastMosaicIdx = idx;
            if (hasAnyVector) {
                hasVectorBeforeLastMosaic = true;
            }
            const RectI b = computeMosaicStrokeBounds(item);
            if (firstMosaic) {
                mosaicUnion = b;
                firstMosaic = false;
            } else {
                mosaicUnion.left = std::min(mosaicUnion.left, b.left);
                mosaicUnion.top = std::min(mosaicUnion.top, b.top);
                mosaicUnion.right = std::max(mosaicUnion.right, b.right);
                mosaicUnion.bottom = std::max(mosaicUnion.bottom, b.bottom);
            }
        } else if (item.type != ToolType::None) {
            hasAnyVector = true;
        }
    };

    for (int i = 0; i < itemCount; ++i) {
        inspectItem(items[static_cast<size_t>(i)], i);
    }
    if (activeAnn) {
        inspectItem(*activeAnn, itemCount);
    }

    const Gdiplus::Rect selGdiRect(
        selectionRect.left,
        selectionRect.top,
        selectionRect.width(),
        selectionRect.height());

    // Zero-allocation fast path when no mosaic annotations exist
    if (lastMosaicIdx < 0) {
        const Gdiplus::GraphicsState saved = g.Save();
        g.SetClip(selGdiRect);
        for (const auto& item : items) {
            renderVectorAnnotation(g, item, 0, 0);
        }
        if (activeAnn) {
            renderVectorAnnotation(g, *activeAnn, 0, 0);
        }
        g.Restore(saved);
        return;
    }

    const RectI selClamped{
        std::max(0, selectionRect.left),
        std::max(0, selectionRect.top),
        std::min(fullCleanBuffer.width, selectionRect.right),
        std::min(fullCleanBuffer.height, selectionRect.bottom)
    };
    if (selClamped.empty()) return;

    RectI mosaicRoi{
        std::max(selClamped.left, mosaicUnion.left),
        std::max(selClamped.top, mosaicUnion.top),
        std::min(selClamped.right, mosaicUnion.right),
        std::min(selClamped.bottom, mosaicUnion.bottom)
    };

    if (!mosaicRoi.empty()) {
        // Expand mosaic preview ROI outward to full 10x10 grid cell boundaries anchored at selClamped origin
        const int relL = mosaicRoi.left - selClamped.left;
        const int relT = mosaicRoi.top - selClamped.top;
        const int relR = mosaicRoi.right - selClamped.left;
        const int relB = mosaicRoi.bottom - selClamped.top;
        mosaicRoi.left = selClamped.left + (relL / kMosaicBlockSize) * kMosaicBlockSize;
        mosaicRoi.top = selClamped.top + (relT / kMosaicBlockSize) * kMosaicBlockSize;
        mosaicRoi.right = std::min(
            selClamped.right,
            selClamped.left + ((relR + kMosaicBlockSize - 1) / kMosaicBlockSize) * kMosaicBlockSize);
        mosaicRoi.bottom = std::min(
            selClamped.bottom,
            selClamped.top + ((relB + kMosaicBlockSize - 1) / kMosaicBlockSize) * kMosaicBlockSize);
    }

    if (mosaicRoi.empty()) {
        if (hasAnyVector) {
            const Gdiplus::GraphicsState saved = g.Save();
            g.SetClip(selGdiRect);
            for (const auto& item : items) {
                renderVectorAnnotation(g, item, 0, 0);
            }
            if (activeAnn) {
                renderVectorAnnotation(g, *activeAnn, 0, 0);
            }
            g.Restore(saved);
        }
        return;
    }

    auto itemAt = [&](int idx) -> const Annotation& {
        return (idx < itemCount) ? items[static_cast<size_t>(idx)] : *activeAnn;
    };

    if (hasVectorBeforeLastMosaic) {
        const Gdiplus::GraphicsState savedVec = g.Save();
        g.SetClip(selGdiRect);
        g.SetClip(
            Gdiplus::Rect(mosaicRoi.left, mosaicRoi.top, mosaicRoi.width(), mosaicRoi.height()),
            Gdiplus::CombineModeExclude);
        for (int i = 0; i < lastMosaicIdx; ++i) {
            const Annotation& item = itemAt(i);
            if (item.type != ToolType::None && item.type != ToolType::Mosaic) {
                renderVectorAnnotation(g, item, 0, 0);
            }
        }
        g.Restore(savedVec);
    }

    PixelBuffer roiBuf = fullCleanBuffer.crop(mosaicRoi);
    if (roiBuf.valid()) {
        PixelBuffer cleanRoi = roiBuf;
        const RectI localClip{0, 0, roiBuf.width, roiBuf.height};
        const int gridOriginX = selClamped.left - mosaicRoi.left;
        const int gridOriginY = selClamped.top - mosaicRoi.top;

        if (hasVectorBeforeLastMosaic) {
            Gdiplus::Bitmap roiBmp(
                roiBuf.width,
                roiBuf.height,
                roiBuf.stride(),
                PixelFormat32bppARGB,
                roiBuf.bgra.data());
            for (int i = 0; i <= lastMosaicIdx; ++i) {
                const Annotation& item = itemAt(i);
                if (item.type == ToolType::Mosaic) {
                    Annotation localAnn = translateAnnotation(item, mosaicRoi.left, mosaicRoi.top);
                    applyMosaicToBufferWithGridOrigin(roiBuf, cleanRoi, localAnn, localClip, gridOriginX, gridOriginY);
                } else if (item.type != ToolType::None) {
                    Gdiplus::Graphics rg(&roiBmp);
                    renderVectorAnnotation(rg, item, mosaicRoi.left, mosaicRoi.top);
                    rg.Flush(Gdiplus::FlushIntentionSync);
                }
            }
            for (size_t i = 3; i < roiBuf.bgra.size(); i += 4) {
                roiBuf.bgra[i] = 255;
            }
        } else {
            for (int i = 0; i <= lastMosaicIdx; ++i) {
                const Annotation& item = itemAt(i);
                if (item.type == ToolType::Mosaic) {
                    Annotation localAnn = translateAnnotation(item, mosaicRoi.left, mosaicRoi.top);
                    applyMosaicToBufferWithGridOrigin(roiBuf, cleanRoi, localAnn, localClip, gridOriginX, gridOriginY);
                }
            }
        }

        Gdiplus::Bitmap drawBmp(
            roiBuf.width,
            roiBuf.height,
            roiBuf.stride(),
            PixelFormat32bppARGB,
            roiBuf.bgra.data());
        const Gdiplus::GraphicsState savedBmp = g.Save();
        g.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
        g.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        g.DrawImage(&drawBmp, mosaicRoi.left, mosaicRoi.top, roiBuf.width, roiBuf.height);
        g.Restore(savedBmp);
    }

    const int totalItems = itemCount + (activeAnn ? 1 : 0);
    if (lastMosaicIdx + 1 < totalItems) {
        const Gdiplus::GraphicsState savedAfter = g.Save();
        g.SetClip(selGdiRect);
        for (int i = lastMosaicIdx + 1; i < totalItems; ++i) {
            renderVectorAnnotation(g, itemAt(i), 0, 0);
        }
        g.Restore(savedAfter);
    }
}

} // namespace qs

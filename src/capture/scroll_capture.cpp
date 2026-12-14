#include "capture/scroll_capture.h"
#include "capture/screen_capture.h"
#include "common/gdi_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <emmintrin.h>
#include <numeric>
#include <utility>
#include <windowsx.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace qs {

namespace {

constexpr wchar_t kScrollBorderClass[] = L"QuickSnipScrollBorderWnd";
constexpr wchar_t kScrollPanelClass[] = L"QuickSnipScrollPanelWnd";

constexpr UINT_PTR kScrollTimerId = 1;
constexpr UINT kAutoScrollIntervalMs = 300;
constexpr UINT kManualPollIntervalMs = 160;
constexpr int kMaxStitchHeight = 24000;

constexpr int kHotkeyEscId = 201;
constexpr int kHotkeyEnterId = 202;
constexpr int kHotkeySaveId = 203;

constexpr int kBorderThickness = 3;
constexpr COLORREF kTransparentKey = RGB(255, 0, 255);

enum PanelBtnId {
    kBtnToggleMode = 1,
    kBtnPauseResume = 2,
    kBtnSave = 3,
    kBtnPin = 4,
    kBtnCancel = 5,
    kBtnFinishCopy = 6
};

constexpr int kSigStrideBytes = 96; // 32 bins * 3 channels (B, G, R)

inline uint64_t computeRowRgbDiffSum(const uint8_t* pA, const uint8_t* pB, int pixelCount) {
    const __m128i rgbMask = _mm_set1_epi32(0x00FFFFFF);
    __m128i acc = _mm_setzero_si128();
    int x = 0;
    for (; x + 16 <= pixelCount; x += 16) {
        const size_t off = static_cast<size_t>(x) * 4;
        const __m128i a0 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pA + off)), rgbMask);
        const __m128i b0 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pB + off)), rgbMask);
        acc = _mm_add_epi64(acc, _mm_sad_epu8(a0, b0));

        const __m128i a1 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pA + off + 16)), rgbMask);
        const __m128i b1 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pB + off + 16)), rgbMask);
        acc = _mm_add_epi64(acc, _mm_sad_epu8(a1, b1));

        const __m128i a2 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pA + off + 32)), rgbMask);
        const __m128i b2 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pB + off + 32)), rgbMask);
        acc = _mm_add_epi64(acc, _mm_sad_epu8(a2, b2));

        const __m128i a3 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pA + off + 48)), rgbMask);
        const __m128i b3 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pB + off + 48)), rgbMask);
        acc = _mm_add_epi64(acc, _mm_sad_epu8(a3, b3));
    }
    for (; x + 4 <= pixelCount; x += 4) {
        const size_t off = static_cast<size_t>(x) * 4;
        const __m128i a0 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pA + off)), rgbMask);
        const __m128i b0 = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pB + off)), rgbMask);
        acc = _mm_add_epi64(acc, _mm_sad_epu8(a0, b0));
    }
    uint64_t lanes[2]{};
    _mm_storeu_si128(reinterpret_cast<__m128i*>(lanes), acc);
    uint64_t sum = lanes[0] + lanes[1];
    for (; x < pixelCount; ++x) {
        const size_t off = static_cast<size_t>(x) * 4;
        sum += static_cast<uint64_t>(std::abs(static_cast<int>(pA[off + 0]) - static_cast<int>(pB[off + 0])));
        sum += static_cast<uint64_t>(std::abs(static_cast<int>(pA[off + 1]) - static_cast<int>(pB[off + 1])));
        sum += static_cast<uint64_t>(std::abs(static_cast<int>(pA[off + 2]) - static_cast<int>(pB[off + 2])));
    }
    return sum;
}

double computeRowRgbMad(
    const PixelBuffer& a,
    const PixelBuffer& b,
    int yA,
    int yB,
    int xStart,
    int xEnd) {
    const int pixelCount = xEnd - xStart;
    if (pixelCount <= 0) {
        return 255.0;
    }
    const size_t xOff = static_cast<size_t>(xStart) * 4;
    const uint64_t diffSum = computeRowRgbDiffSum(a.rowPtr(yA) + xOff, b.rowPtr(yB) + xOff, pixelCount);
    return static_cast<double>(diffSum) / static_cast<double>(static_cast<uint64_t>(pixelCount) * 3);
}

double computeBandRgbMad(
    const PixelBuffer& prev,
    const PixelBuffer& curr,
    int prevStartY,
    int currStartY,
    int rows,
    int xStart,
    int xEnd) {
    const int pixelCount = xEnd - xStart;
    if (rows <= 0 || pixelCount <= 0) {
        return 255.0;
    }
    const size_t xOff = static_cast<size_t>(xStart) * 4;
    uint64_t diffSum = 0;
    for (int r = 0; r < rows; ++r) {
        diffSum += computeRowRgbDiffSum(
            prev.rowPtr(prevStartY + r) + xOff,
            curr.rowPtr(currStartY + r) + xOff,
            pixelCount);
    }
    const uint64_t count = static_cast<uint64_t>(rows) * static_cast<uint64_t>(pixelCount) * 3;
    return static_cast<double>(diffSum) / static_cast<double>(count);
}

struct OverlapAnalysis {
    ScrollStitcher::StitchStepResult step;
    int stickyFooterH = 0;
};

// Verify that a candidate sticky band is genuine UI chrome (has horizontal detail or border edge)
// rather than an accidental strip of uniform blank page background between cards/paragraphs.
bool hasStickyChromeStructure(
    const PixelBuffer& img,
    int startY,
    int rows,
    int xStart,
    int xEnd) {
    if (rows <= 0 || xEnd <= xStart) {
        return false;
    }
    const int span = xEnd - xStart;
    const int step = (span >= 16) ? 2 : 1;

    double firstRowMeanB = 0.0;
    double firstRowMeanG = 0.0;
    double firstRowMeanR = 0.0;
    double maxHorizontalDev = 0.0;
    double maxVerticalRowDiff = 0.0;

    for (int r = 0; r < rows; ++r) {
        const uint8_t* row = img.rowPtr(startY + r);
        double sumB = 0.0;
        double sumG = 0.0;
        double sumR = 0.0;
        int count = 0;
        for (int x = xStart; x < xEnd; x += step) {
            const size_t idx = static_cast<size_t>(x) * 4;
            sumB += row[idx + 0];
            sumG += row[idx + 1];
            sumR += row[idx + 2];
            ++count;
        }
        if (count <= 0) {
            continue;
        }
        const double meanB = sumB / count;
        const double meanG = sumG / count;
        const double meanR = sumR / count;

        if (r == 0) {
            firstRowMeanB = meanB;
            firstRowMeanG = meanG;
            firstRowMeanR = meanR;
        } else {
            const double vDiff = (std::fabs(meanB - firstRowMeanB) +
                                  std::fabs(meanG - firstRowMeanG) +
                                  std::fabs(meanR - firstRowMeanR)) / 3.0;
            if (vDiff > maxVerticalRowDiff) {
                maxVerticalRowDiff = vDiff;
            }
        }

        double devSum = 0.0;
        for (int x = xStart; x < xEnd; x += step) {
            const size_t idx = static_cast<size_t>(x) * 4;
            devSum += (std::fabs(static_cast<double>(row[idx + 0]) - meanB) +
                       std::fabs(static_cast<double>(row[idx + 1]) - meanG) +
                       std::fabs(static_cast<double>(row[idx + 2]) - meanR)) / 3.0;
        }
        const double rowDev = devSum / count;
        if (rowDev > maxHorizontalDev) {
            maxHorizontalDev = rowDev;
        }
    }

    return (maxHorizontalDev >= 1.8) || (maxVerticalRowDiff >= 3.0);
}

void buildRowSignaturesU8(
    const PixelBuffer& img,
    int xStart,
    int xEnd,
    int numBins,
    std::vector<uint8_t>& outSigs) {
    const int h = img.height;
    outSigs.assign(static_cast<size_t>(h) * static_cast<size_t>(kSigStrideBytes), 0);
    const int span = xEnd - xStart;
    if (h <= 0 || span <= 0 || numBins <= 0) {
        return;
    }

    struct BinSpan {
        int offsetBytes;
        int width;
    };
    BinSpan bins[32]{};
    for (int b = 0; b < numBins; ++b) {
        const int bx0 = xStart + (b * span) / numBins;
        const int bx1 = std::min(xEnd, std::max(bx0 + 1, xStart + ((b + 1) * span) / numBins));
        bins[b].offsetBytes = bx0 * 4;
        bins[b].width = std::max(0, bx1 - bx0);
    }

    for (int r = 0; r < h; ++r) {
        const uint8_t* row = img.rowPtr(r);
        uint8_t* dst = outSigs.data() + static_cast<size_t>(r) * static_cast<size_t>(kSigStrideBytes);
        for (int b = 0; b < numBins; ++b) {
            const int bw = bins[b].width;
            if (bw <= 0) {
                continue;
            }
            const uint8_t* p = row + bins[b].offsetBytes;
            uint32_t sumB = 0;
            uint32_t sumG = 0;
            uint32_t sumR = 0;
            for (int x = 0; x < bw; ++x, p += 4) {
                sumB += p[0];
                sumG += p[1];
                sumR += p[2];
            }
            const uint32_t half = static_cast<uint32_t>(bw) / 2;
            dst[b * 3 + 0] = static_cast<uint8_t>((sumB + half) / static_cast<uint32_t>(bw));
            dst[b * 3 + 1] = static_cast<uint8_t>((sumG + half) / static_cast<uint32_t>(bw));
            dst[b * 3 + 2] = static_cast<uint8_t>((sumR + half) / static_cast<uint32_t>(bw));
        }
    }
}

void computeFrameSignatureParams(int w, int& xStart, int& xEnd, int& numBins) {
    const int marginL = std::min(4, w / 8);
    const int marginR = (w > 64) ? 22 : std::min(4, w / 8);
    xStart = marginL;
    xEnd = std::max(xStart + 1, w - marginR);
    numBins = std::max(1, std::min(32, xEnd - xStart));
}

OverlapAnalysis analyzeVerticalOverlap(
    const PixelBuffer& prev,
    const PixelBuffer& curr,
    const std::vector<uint8_t>* cachedPrevSigs,
    std::vector<uint8_t>* outCurrSigs,
    bool* outCurrSigsBuilt) {
    if (outCurrSigsBuilt) {
        *outCurrSigsBuilt = false;
    }
    OverlapAnalysis out{};
    if (!prev.valid() || !curr.valid() ||
        prev.width != curr.width || prev.height != curr.height) {
        return out;
    }

    const int w = curr.width;
    const int h = curr.height;
    if (w < 8 || h < 32) {
        return out;
    }

    int xStart = 0;
    int xEnd = 0;
    int numBins = 0;
    computeFrameSignatureParams(w, xStart, xEnd, numBins);

    // 1. Check if frames are identical (dy == 0)
    const int marginY = std::min(4, h / 8);
    const double fullMad = computeBandRgbMad(
        prev, curr, marginY, marginY, std::max(1, h - 2 * marginY), xStart, xEnd);
    if (fullMad < 1.2) {
        out.step.appended = false;
        out.step.reachedBottom = true;
        out.step.offsetY = 0;
        out.step.stickyHeaderH = 0;
        out.step.matchScore = fullMad;
        return out;
    }

    // 2. Detect sticky header (up to 25% height) and sticky footer (up to 15% height)
    const int maxStickyTop = h / 4;
    int stickyTop = 0;
    for (int y = 0; y < maxStickyTop; ++y) {
        if (computeRowRgbMad(prev, curr, y, y, xStart, xEnd) < 2.0) {
            stickyTop = y + 1;
        } else {
            break;
        }
    }
    if (stickyTop < 16 || !hasStickyChromeStructure(curr, 0, stickyTop, xStart, xEnd)) {
        stickyTop = 0;
    }

    const int maxStickyBot = (h * 15) / 100;
    int stickyBot = 0;
    for (int i = 0; i < maxStickyBot; ++i) {
        const int y = h - 1 - i;
        if (y <= stickyTop) {
            break;
        }
        if (computeRowRgbMad(prev, curr, y, y, xStart, xEnd) < 2.0) {
            stickyBot = i + 1;
        } else {
            break;
        }
    }
    if (stickyBot < 12 || !hasStickyChromeStructure(curr, h - stickyBot, stickyBot, xStart, xEnd)) {
        stickyBot = 0;
    }

    int topY = stickyTop;
    int botY = h - stickyBot;
    int bandH = botY - topY;
    if (bandH < 24) {
        stickyTop = 0;
        stickyBot = 0;
        topY = 0;
        botY = h;
        bandH = h;
    }

    out.step.stickyHeaderH = stickyTop;
    out.stickyFooterH = stickyBot;

    const double bandZeroMad = computeBandRgbMad(prev, curr, topY, topY, bandH, xStart, xEnd);
    if (bandZeroMad < 1.2) {
        out.step.appended = false;
        out.step.reachedBottom = true;
        out.step.offsetY = 0;
        out.step.matchScore = bandZeroMad;
        return out;
    }

    const int minOverlap = std::max(16, bandH / 6);
    const int minDy = 6;
    const int maxDy = std::min(bandH - 16, bandH - minOverlap);
    if (maxDy < minDy) {
        out.step.matchScore = bandZeroMad;
        return out;
    }

    // 3. Stage 1: Fast coarse search using cached 32-bin uint8 RGB row signatures + SSE2 _mm_sad_epu8
    const size_t expectedSigBytes = static_cast<size_t>(h) * static_cast<size_t>(kSigStrideBytes);
    std::vector<uint8_t> tmpPrevSigs;
    const std::vector<uint8_t>* prevSigsVec = cachedPrevSigs;
    if (!prevSigsVec || prevSigsVec->size() != expectedSigBytes) {
        buildRowSignaturesU8(prev, xStart, xEnd, numBins, tmpPrevSigs);
        prevSigsVec = &tmpPrevSigs;
    }

    std::vector<uint8_t> tmpCurrSigs;
    std::vector<uint8_t>* currSigsVec = outCurrSigs ? outCurrSigs : &tmpCurrSigs;
    buildRowSignaturesU8(curr, xStart, xEnd, numBins, *currSigsVec);
    if (outCurrSigsBuilt && outCurrSigs) {
        *outCurrSigsBuilt = true;
    }

    struct CoarseCandidate {
        int dy = 0;
        double score = 1e9;
    };
    std::vector<CoarseCandidate> allCoarse;
    allCoarse.reserve(static_cast<size_t>(maxDy - minDy + 1));

    const uint8_t* prevBase = prevSigsVec->data() + static_cast<size_t>(topY) * static_cast<size_t>(kSigStrideBytes);
    const uint8_t* currBase = currSigsVec->data() + static_cast<size_t>(topY) * static_cast<size_t>(kSigStrideBytes);
    const double sigCols = static_cast<double>(numBins * 3);

    for (int dy = minDy; dy <= maxDy; ++dy) {
        const int overlapH = bandH - dy;
        __m128i acc = _mm_setzero_si128();
        for (int r = 0; r < overlapH; ++r) {
            const __m128i* pA = reinterpret_cast<const __m128i*>(
                prevBase + static_cast<size_t>(r + dy) * static_cast<size_t>(kSigStrideBytes));
            const __m128i* pB = reinterpret_cast<const __m128i*>(
                currBase + static_cast<size_t>(r) * static_cast<size_t>(kSigStrideBytes));
            acc = _mm_add_epi64(acc, _mm_sad_epu8(_mm_loadu_si128(pA + 0), _mm_loadu_si128(pB + 0)));
            acc = _mm_add_epi64(acc, _mm_sad_epu8(_mm_loadu_si128(pA + 1), _mm_loadu_si128(pB + 1)));
            acc = _mm_add_epi64(acc, _mm_sad_epu8(_mm_loadu_si128(pA + 2), _mm_loadu_si128(pB + 2)));
            acc = _mm_add_epi64(acc, _mm_sad_epu8(_mm_loadu_si128(pA + 3), _mm_loadu_si128(pB + 3)));
            acc = _mm_add_epi64(acc, _mm_sad_epu8(_mm_loadu_si128(pA + 4), _mm_loadu_si128(pB + 4)));
            acc = _mm_add_epi64(acc, _mm_sad_epu8(_mm_loadu_si128(pA + 5), _mm_loadu_si128(pB + 5)));
        }
        uint64_t lanes[2]{};
        _mm_storeu_si128(reinterpret_cast<__m128i*>(lanes), acc);
        const uint64_t diffSum = lanes[0] + lanes[1];
        const double coarseMad = static_cast<double>(diffSum) / (static_cast<double>(overlapH) * sigCols);
        const double tieBreak = 0.35 * (static_cast<double>(dy) / static_cast<double>(bandH));
        allCoarse.push_back(CoarseCandidate{dy, coarseMad + tieBreak});
    }

    std::sort(allCoarse.begin(), allCoarse.end(),
        [](const CoarseCandidate& a, const CoarseCandidate& b) {
            return a.score < b.score;
        });

    std::vector<int> topPeaks;
    topPeaks.reserve(8);
    for (const CoarseCandidate& cand : allCoarse) {
        bool nearExisting = false;
        for (int existingDy : topPeaks) {
            if (std::abs(cand.dy - existingDy) < 3) {
                nearExisting = true;
                break;
            }
        }
        if (!nearExisting) {
            topPeaks.push_back(cand.dy);
            if (topPeaks.size() >= 8) {
                break;
            }
        }
    }

    // 4. Stage 2: Exact pixel verification on top peaks and neighbors
    std::vector<int> evalOffsets;
    evalOffsets.reserve(topPeaks.size() * 5);
    for (int peakDy : topPeaks) {
        for (int delta = -2; delta <= 2; ++delta) {
            const int dy = peakDy + delta;
            if (dy >= minDy && dy <= maxDy) {
                if (std::find(evalOffsets.begin(), evalOffsets.end(), dy) == evalOffsets.end()) {
                    evalOffsets.push_back(dy);
                }
            }
        }
    }

    int bestDy = 0;
    double bestRawMad = 1e9;
    double bestRankScore = 1e9;

    for (int dy : evalOffsets) {
        const int overlapH = bandH - dy;
        const double rawMad = computeBandRgbMad(prev, curr, topY + dy, topY, overlapH, xStart, xEnd);
        // Gentle preference for larger overlap so blank white tails never beat real content matches
        const double overlapPenalty = 0.45 * (static_cast<double>(dy) / static_cast<double>(bandH));
        const double rankScore = rawMad + overlapPenalty;
        if (rankScore < bestRankScore) {
            bestRankScore = rankScore;
            bestRawMad = rawMad;
            bestDy = dy;
        }
    }

    out.step.matchScore = bestRawMad;
    if (bestDy > 0 && bestRawMad < 14.0 && (bestRawMad + 0.3 < bandZeroMad)) {
        // Confirm stickyTop truly stayed pinned rather than scrolling up from prev[bestDy..bestDy+stickyTop)
        if (stickyTop > 0 && bestDy + stickyTop <= h) {
            const double pinnedMad = computeBandRgbMad(prev, curr, 0, 0, stickyTop, xStart, xEnd);
            const double scrolledMad = computeBandRgbMad(prev, curr, bestDy, 0, stickyTop, xStart, xEnd);
            if (scrolledMad <= pinnedMad + 0.5) {
                stickyTop = 0;
                out.step.stickyHeaderH = 0;
            }
        }
        if (stickyBot > 0 && h - stickyBot - bestDy >= 0) {
            const double pinnedBotMad = computeBandRgbMad(
                prev, curr, h - stickyBot, h - stickyBot, stickyBot, xStart, xEnd);
            const double scrolledBotMad = computeBandRgbMad(
                prev, curr, h - stickyBot, h - stickyBot - bestDy, stickyBot, xStart, xEnd);
            if (scrolledBotMad <= pinnedBotMad + 0.5) {
                stickyBot = 0;
                out.stickyFooterH = 0;
            }
        }

        out.step.appended = true;
        out.step.reachedBottom = false;
        out.step.offsetY = bestDy;
    } else {
        out.step.appended = false;
        out.step.reachedBottom = (bandZeroMad < 2.2);
        out.step.offsetY = 0;
    }

    return out;
}

} // namespace

// ============================================================================
// ScrollStitcher
// ============================================================================

void ScrollStitcher::reset(int maxTotalHeight) {
    stitched_ = {};
    lastFrame_ = {};
    prevSigs_ = {};
    currSigsBuf_ = {};
    cachedSigWidth_ = 0;
    cachedSigHeight_ = 0;
    maxTotalHeight_ = maxTotalHeight > 64 ? maxTotalHeight : 24000;
    frameCount_ = 0;
    unchangedStreak_ = 0;
}

PixelBuffer ScrollStitcher::takeStitched() {
    PixelBuffer out = std::move(stitched_);
    reset(maxTotalHeight_);
    return out;
}

ScrollStitcher::StitchStepResult ScrollStitcher::findVerticalOverlap(
    const PixelBuffer& prev,
    const PixelBuffer& curr) const {
    return analyzeVerticalOverlap(prev, curr, nullptr, nullptr, nullptr).step;
}

ScrollStitcher::StitchStepResult ScrollStitcher::pushFrame(const PixelBuffer& frame) {
    StitchStepResult res{};
    if (!frame.valid()) {
        return res;
    }

    // Frame 0 initialization (or dimension reset)
    if (frameCount_ == 0 || !stitched_.valid() ||
        frame.width != stitched_.width || frame.height != lastFrame_.height) {
        stitched_ = frame;
        if (stitched_.height > maxTotalHeight_) {
            stitched_ = stitched_.crop(RectI{0, 0, stitched_.width, maxTotalHeight_});
        }
        lastFrame_ = frame;
        if (frame.width >= 8 && frame.height >= 32) {
            int xStart = 0;
            int xEnd = 0;
            int numBins = 0;
            computeFrameSignatureParams(frame.width, xStart, xEnd, numBins);
            buildRowSignaturesU8(lastFrame_, xStart, xEnd, numBins, prevSigs_);
            cachedSigWidth_ = frame.width;
            cachedSigHeight_ = frame.height;
        } else {
            prevSigs_.clear();
            cachedSigWidth_ = 0;
            cachedSigHeight_ = 0;
        }
        frameCount_ = 1;
        unchangedStreak_ = 0;
        res.appended = true;
        res.reachedBottom = false;
        res.offsetY = 0;
        res.stickyHeaderH = 0;
        res.matchScore = 0.0;
        return res;
    }

    const std::vector<uint8_t>* cachedPrevPtr =
        (cachedSigWidth_ == lastFrame_.width && cachedSigHeight_ == lastFrame_.height)
            ? &prevSigs_
            : nullptr;
    bool currSigsBuilt = false;
    const OverlapAnalysis analysis = analyzeVerticalOverlap(
        lastFrame_, frame, cachedPrevPtr, &currSigsBuf_, &currSigsBuilt);
    res = analysis.step;

    if (res.reachedBottom) {
        ++unchangedStreak_;
        res.appended = false;
        return res;
    }

    if (!res.appended || res.offsetY <= 0) {
        return res;
    }

    if (stitched_.height >= maxTotalHeight_) {
        ++unchangedStreak_;
        res.appended = false;
        res.reachedBottom = true;
        res.offsetY = 0;
        return res;
    }

    const int w = frame.width;
    const int h = frame.height;
    const int dy = res.offsetY;
    const int stickyBot = std::clamp(analysis.stickyFooterH, 0, std::max(0, h - dy));
    const int botY = h - stickyBot;

    int effectiveDy = dy;
    if (stitched_.height + effectiveDy > maxTotalHeight_) {
        effectiveDy = maxTotalHeight_ - stitched_.height;
    }
    if (effectiveDy <= 0) {
        ++unchangedStreak_;
        res.appended = false;
        res.reachedBottom = true;
        res.offsetY = 0;
        return res;
    }

    const int oldH = stitched_.height;
    const int overwrittenFooter = std::min(stickyBot, oldH);
    const int keepH = oldH - overwrittenFooter;
    const int srcStartY = std::clamp(botY - dy, 0, h);
    const int copyRows = std::clamp(effectiveDy + overwrittenFooter, 0, h - srcStartY);
    if (copyRows <= overwrittenFooter) {
        res.appended = false;
        return res;
    }

    const int newH = keepH + copyRows;
    stitched_.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(newH) * 4);
    stitched_.height = newH;

    const size_t rowBytes = static_cast<size_t>(w) * 4;
    for (int r = 0; r < copyRows; ++r) {
        std::memcpy(stitched_.rowPtr(keepH + r), frame.rowPtr(srcStartY + r), rowBytes);
    }

    lastFrame_ = frame;
    if (currSigsBuilt) {
        std::swap(prevSigs_, currSigsBuf_);
        cachedSigWidth_ = w;
        cachedSigHeight_ = h;
    } else {
        prevSigs_.clear();
        cachedSigWidth_ = 0;
        cachedSigHeight_ = 0;
    }
    unchangedStreak_ = 0;
    ++frameCount_;

    res.appended = true;
    res.offsetY = newH - oldH;
    res.reachedBottom = (newH >= maxTotalHeight_);
    return res;
}

// ============================================================================
// ScrollCaptureController
// ============================================================================

ScrollCaptureController::ScrollCaptureController() = default;

ScrollCaptureController::~ScrollCaptureController() {
    stopAndDestroy();
}

bool ScrollCaptureController::start(
    HINSTANCE hInst,
    HWND ownerTrayHwnd,
    const RectI& screenRect,
    ScrollCaptureCallbacks callbacks) {
    stopAndDestroy();

    if (screenRect.width() < 32 || screenRect.height() < 32) {
        return false;
    }

    hInst_ = hInst ? hInst : GetModuleHandleW(nullptr);
    ownerHwnd_ = ownerTrayHwnd;
    captureRect_ = screenRect;
    callbacks_ = std::move(callbacks);

    stitcher_.reset(kMaxStitchHeight);
    autoScroll_ = false;
    paused_ = false;
    reachedBottom_ = false;
    hoverBtn_ = -1;
    statusText_ = L"手动滚动中(向下滚轮)";

    // Bind the scroll target before any of our own windows exist
    {
        const POINT center{
            captureRect_.left + captureRect_.width() / 2,
            captureRect_.top + captureRect_.height() / 2};
        HWND hit = WindowFromPoint(center);
        targetRootHwnd_ = hit ? GetAncestor(hit, GA_ROOT) : nullptr;
    }

    // Capture initial clean frame before creating overlay windows
    PixelBuffer initialFrame;
    if (!captureScreenRect(captureRect_, initialFrame)) {
        targetRootHwnd_ = nullptr;
        return false;
    }
    stitcher_.pushFrame(initialFrame);
    initialFrame = {};

    // Register window classes once
    WNDCLASSEXW wcBorder{};
    wcBorder.cbSize = sizeof(wcBorder);
    if (!GetClassInfoExW(hInst_, kScrollBorderClass, &wcBorder)) {
        wcBorder = {};
        wcBorder.cbSize = sizeof(wcBorder);
        wcBorder.lpfnWndProc = borderWndProc;
        wcBorder.hInstance = hInst_;
        wcBorder.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wcBorder.lpszClassName = kScrollBorderClass;
        RegisterClassExW(&wcBorder);
    }

    WNDCLASSEXW wcPanel{};
    wcPanel.cbSize = sizeof(wcPanel);
    if (!GetClassInfoExW(hInst_, kScrollPanelClass, &wcPanel)) {
        wcPanel = {};
        wcPanel.cbSize = sizeof(wcPanel);
        wcPanel.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
        wcPanel.lpfnWndProc = panelWndProc;
        wcPanel.hInstance = hInst_;
        wcPanel.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wcPanel.lpszClassName = kScrollPanelClass;
        RegisterClassExW(&wcPanel);
    }

    // 1. Create click-through green border OUTSIDE captureRect_
    const int bx = captureRect_.left - kBorderThickness;
    const int by = captureRect_.top - kBorderThickness;
    const int bw = captureRect_.width() + kBorderThickness * 2;
    const int bh = captureRect_.height() + kBorderThickness * 2;

    borderHwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kScrollBorderClass,
        L"",
        WS_POPUP,
        bx, by, bw, bh,
        nullptr, nullptr, hInst_, this);
    if (!borderHwnd_) {
        stopAndDestroy();
        return false;
    }
    SetLayeredWindowAttributes(borderHwnd_, kTransparentKey, 255, LWA_COLORKEY);
    SetWindowDisplayAffinity(borderHwnd_, WDA_EXCLUDEFROMCAPTURE);

    // 2. Position & create floating preview/control panel
    const float scale = std::max(1.0f, getDpiScaleForPoint(captureRect_.right, captureRect_.top));
    const int panelW = static_cast<int>(std::lround(244.0f * scale));
    const int panelH = static_cast<int>(std::lround(432.0f * scale));
    const int gap = static_cast<int>(std::lround(12.0f * scale));

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    HMONITOR hMon = MonitorFromPoint(POINT{captureRect_.right, captureRect_.top}, MONITOR_DEFAULTTONEAREST);
    RECT workArea{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        workArea = mi.rcWork;
    }

    int px = captureRect_.right + gap;
    if (px + panelW > workArea.right) {
        px = captureRect_.left - gap - panelW;
    }
    if (px < workArea.left) {
        px = std::max(static_cast<int>(workArea.left) + 8, static_cast<int>(workArea.right) - panelW - 8);
    }
    int py = std::clamp(
        captureRect_.top,
        static_cast<int>(workArea.top) + 8,
        std::max(static_cast<int>(workArea.top) + 8, static_cast<int>(workArea.bottom) - panelH - 8));

    panelHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kScrollPanelClass,
        L"长截图",
        WS_POPUP,
        px, py, panelW, panelH,
        nullptr, nullptr, hInst_, this);
    if (!panelHwnd_) {
        stopAndDestroy();
        return false;
    }
    SetWindowDisplayAffinity(panelHwnd_, WDA_EXCLUDEFROMCAPTURE);

    active_ = true;
    updatePanelLayout();

    ShowWindow(borderHwnd_, SW_SHOWNOACTIVATE);
    UpdateWindow(borderHwnd_);
    ShowWindow(panelHwnd_, SW_SHOWNOACTIVATE);
    UpdateWindow(panelHwnd_);

    // Register temporary shortcut keys so Esc / Enter / Ctrl+S work even while target app keeps focus
    RegisterHotKey(panelHwnd_, kHotkeyEscId, 0, VK_ESCAPE);
    RegisterHotKey(panelHwnd_, kHotkeyEnterId, 0, VK_RETURN);
    RegisterHotKey(panelHwnd_, kHotkeySaveId, MOD_CONTROL, 'S');

    if (SetTimer(panelHwnd_, kScrollTimerId, kManualPollIntervalMs, nullptr) == 0) {
        stopAndDestroy();
        return false;
    }
    return true;
}

void ScrollCaptureController::stopAndDestroy() {
    active_ = false;
    if (panelHwnd_) {
        KillTimer(panelHwnd_, kScrollTimerId);
        UnregisterHotKey(panelHwnd_, kHotkeyEscId);
        UnregisterHotKey(panelHwnd_, kHotkeyEnterId);
        UnregisterHotKey(panelHwnd_, kHotkeySaveId);
        HWND hwnd = panelHwnd_;
        panelHwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
    }
    if (borderHwnd_) {
        HWND hwnd = borderHwnd_;
        borderHwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
    }
    targetRootHwnd_ = nullptr;
    cachedPreviewBmp_.reset();
    cachedPreviewFrame_ = -1;
    stitcher_.reset(kMaxStitchHeight);
}

void ScrollCaptureController::finishWith(ScrollFinishAction action) {
    if (!active_) {
        return;
    }
    PixelBuffer finalImage;
    if (action != ScrollFinishAction::Cancel) {
        finalImage = stitcher_.takeStitched();
    }
    auto finishCb = callbacks_.onFinished;
    stopAndDestroy();
    if (finishCb) {
        finishCb(finalImage, action);
    }
}

bool ScrollCaptureController::isTargetUsable() const {
    if (!targetRootHwnd_) {
        return true;
    }
    return IsWindow(targetRootHwnd_) && IsWindowVisible(targetRootHwnd_) && !IsIconic(targetRootHwnd_);
}

void ScrollCaptureController::pauseAutoScroll(const wchar_t* status) {
    paused_ = true;
    statusText_ = status;
    updatePanelLayout();
    if (panelHwnd_) {
        InvalidateRect(panelHwnd_, nullptr, FALSE);
    }
}

void ScrollCaptureController::onTimerTick() {
    if (!active_) {
        return;
    }

    if (autoScroll_) {
        if (paused_ || reachedBottom_) {
            return;
        }
        if (!isTargetUsable()) {
            pauseAutoScroll(L"目标窗口不可用,已暂停");
            return;
        }
        if (!captureAndStitchStep()) {
            pauseAutoScroll(L"截取失败,已暂停");
            return;
        }
        if (reachedBottom_) {
            return;
        }
        if (stitcher_.consecutiveUnchanged() >= 2) {
            reachedBottom_ = true;
            paused_ = true;
            statusText_ = L"已滚动到底部";
            updatePanelLayout();
            if (panelHwnd_) {
                InvalidateRect(panelHwnd_, nullptr, FALSE);
            }
        } else {
            sendScrollWheel();
        }
    } else {
        if (!paused_) {
            captureAndStitchStep();
        }
    }
}

bool ScrollCaptureController::captureAndStitchStep() {
    PixelBuffer frame;
    if (!captureScreenRect(captureRect_, frame)) {
        return false;
    }
    const auto res = stitcher_.pushFrame(frame);
    if (res.reachedBottom && stitcher_.stitched().height >= kMaxStitchHeight) {
        reachedBottom_ = true;
        paused_ = true;
        statusText_ = L"已达到最大高度";
        updatePanelLayout();
        if (panelHwnd_) {
            InvalidateRect(panelHwnd_, nullptr, FALSE);
        }
    } else if (res.appended) {
        reachedBottom_ = false;
        statusText_ = autoScroll_ ? L"自动滚动中..." : L"手动滚动中(向下滚轮)";
        if (panelHwnd_) {
            InvalidateRect(panelHwnd_, nullptr, FALSE);
        }
    }
    return true;
}

void ScrollCaptureController::sendScrollWheel() {
    if (!active_) {
        return;
    }
    if (!isTargetUsable()) {
        pauseAutoScroll(L"目标窗口不可用,已暂停");
        return;
    }

    POINT curPt{};
    GetCursorPos(&curPt);

    bool insidePanel = false;
    if (panelHwnd_) {
        RECT panelRc{};
        if (GetWindowRect(panelHwnd_, &panelRc) && PtInRect(&panelRc, curPt)) {
            insidePanel = true;
        }
    }

    const int cx = captureRect_.left + captureRect_.width() / 2;
    const int cy = captureRect_.top + captureRect_.height() / 2;
    const bool cursorInCapture = !insidePanel && captureRect_.contains(curPt.x, curPt.y);

    // The wheel goes to whatever is under the cursor: make sure that is still the bound target
    if (targetRootHwnd_) {
        const POINT wheelPt = cursorInCapture ? curPt : POINT{cx, cy};
        HWND hit = WindowFromPoint(wheelPt);
        if (!hit || GetAncestor(hit, GA_ROOTOWNER) != GetAncestor(targetRootHwnd_, GA_ROOTOWNER)) {
            pauseAutoScroll(L"目标窗口被遮挡,已暂停");
            return;
        }
    }

    if (!insidePanel && !cursorInCapture) {
        SetCursorPos(cx, cy);
    }

    bool restoreCursor = false;
    if (insidePanel) {
        SetCursorPos(cx, cy);
        restoreCursor = true;
    }

    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(-360);
    SendInput(1, &input, sizeof(INPUT));

    if (restoreCursor) {
        SetCursorPos(curPt.x, curPt.y);
    }
}

void ScrollCaptureController::updatePanelLayout() {
    if (!panelHwnd_) {
        return;
    }
    RECT rc{};
    GetClientRect(panelHwnd_, &rc);
    const int cw = rc.right - rc.left;
    const int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) {
        return;
    }

    const float scale = std::max(1.0f, getDpiScaleForWindow(panelHwnd_));
    const int pad = static_cast<int>(std::lround(12.0f * scale));
    const int headerH = static_cast<int>(std::lround(54.0f * scale));
    const int btnH = static_cast<int>(std::lround(32.0f * scale));
    const int gap = static_cast<int>(std::lround(8.0f * scale));
    const int controlsH = btnH * 3 + gap * 2 + pad;

    const int previewTop = headerH;
    const int previewBottom = std::max(previewTop + 40, ch - controlsH - gap);
    previewArea_ = RectI{pad, previewTop, cw - pad, previewBottom};

    const int colW = (cw - pad * 2 - gap) / 2;
    const int col1X = pad;
    const int col2X = pad + colW + gap;
    const int row1Y = ch - controlsH;
    const int row2Y = row1Y + btnH + gap;
    const int row3Y = row2Y + btnH + gap;

    buttons_.clear();
    buttons_.push_back(PanelButton{
        RectI{col1X, row1Y, col1X + colW, row1Y + btnH},
        autoScroll_ ? L"切换手动" : L"开启自动滚动",
        kBtnToggleMode,
        false,
        autoScroll_
    });
    buttons_.push_back(PanelButton{
        RectI{col2X, row1Y, col2X + colW, row1Y + btnH},
        L"暂停/继续",
        kBtnPauseResume,
        false,
        paused_
    });
    buttons_.push_back(PanelButton{
        RectI{col1X, row2Y, col1X + colW, row2Y + btnH},
        L"保存",
        kBtnSave,
        false,
        false
    });
    buttons_.push_back(PanelButton{
        RectI{col2X, row2Y, col2X + colW, row2Y + btnH},
        L"贴图",
        kBtnPin,
        false,
        false
    });
    buttons_.push_back(PanelButton{
        RectI{col1X, row3Y, col1X + colW, row3Y + btnH},
        L"取消",
        kBtnCancel,
        false,
        false
    });
    buttons_.push_back(PanelButton{
        RectI{col2X, row3Y, col2X + colW, row3Y + btnH},
        L"完成复制",
        kBtnFinishCopy,
        true,
        false
    });
}

void ScrollCaptureController::paintBorder(HDC hdc) {
    if (!borderHwnd_) {
        return;
    }
    RECT rc{};
    GetClientRect(borderHwnd_, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;

    HBRUSH keyBrush = CreateSolidBrush(kTransparentKey);
    FillRect(hdc, &rc, keyBrush);
    DeleteObject(keyBrush);

    HBRUSH greenBrush = CreateSolidBrush(RGB(7, 193, 96));
    RECT topStrip{0, 0, w, kBorderThickness};
    RECT botStrip{0, h - kBorderThickness, w, h};
    RECT leftStrip{0, 0, kBorderThickness, h};
    RECT rightStrip{w - kBorderThickness, 0, w, h};
    FillRect(hdc, &topStrip, greenBrush);
    FillRect(hdc, &botStrip, greenBrush);
    FillRect(hdc, &leftStrip, greenBrush);
    FillRect(hdc, &rightStrip, greenBrush);
    DeleteObject(greenBrush);
}

void ScrollCaptureController::paintPanel(HDC hdc) {
    if (!panelHwnd_) {
        return;
    }
    RECT rc{};
    GetClientRect(panelHwnd_, &rc);
    const int cw = rc.right - rc.left;
    const int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) {
        return;
    }

    HDC memDc = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ oldBmp = SelectObject(memDc, memBmp);

    {
        Gdiplus::Graphics g(memDc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);

        const float scale = std::max(1.0f, getDpiScaleForWindow(panelHwnd_));
        const float pad = 12.0f * scale;

        // Background & crisp outer border
        Gdiplus::SolidBrush bgBrush(Gdiplus::Color(255, 30, 32, 37));
        g.FillRectangle(&bgBrush, 0, 0, cw, ch);
        Gdiplus::Pen borderPen(Gdiplus::Color(255, 58, 63, 75), 1.0f);
        g.DrawRectangle(&borderPen, 0, 0, cw - 1, ch - 1);

        Gdiplus::FontFamily fontFamily(L"Microsoft YaHei UI");
        Gdiplus::Font titleFont(&fontFamily, 12.5f * scale, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font subFont(&fontFamily, 11.5f * scale, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::Font btnFont(&fontFamily, 12.0f * scale, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

        // Title + live dimensions
        const PixelBuffer& img = stitcher_.stitched();
        const std::wstring dimStr = std::to_wstring(img.width) + L"×" + std::to_wstring(img.height);

        Gdiplus::SolidBrush whiteBrush(Gdiplus::Color(255, 244, 246, 250));
        Gdiplus::SolidBrush dimBrush(Gdiplus::Color(255, 168, 176, 190));
        Gdiplus::SolidBrush greenTextBrush(Gdiplus::Color(255, 7, 193, 96));

        Gdiplus::RectF titleRect(pad, 10.0f * scale, static_cast<float>(cw) - pad * 2.0f, 20.0f * scale);
        g.DrawString(L"长截图", -1, &titleFont, titleRect, nullptr, &whiteBrush);

        Gdiplus::StringFormat rightFmt;
        rightFmt.SetAlignment(Gdiplus::StringAlignmentFar);
        g.DrawString(dimStr.c_str(), -1, &subFont, titleRect, &rightFmt, &dimBrush);

        Gdiplus::RectF statusRect(pad, 31.0f * scale, static_cast<float>(cw) - pad * 2.0f, 18.0f * scale);
        Gdiplus::Brush* statusBrush = reachedBottom_ ? static_cast<Gdiplus::Brush*>(&dimBrush)
                                                     : static_cast<Gdiplus::Brush*>(&greenTextBrush);
        g.DrawString(statusText_.c_str(), -1, &subFont, statusRect, nullptr, statusBrush);

        // Live preview area
        if (!previewArea_.empty()) {
            const float px = static_cast<float>(previewArea_.left);
            const float py = static_cast<float>(previewArea_.top);
            const float pw = static_cast<float>(previewArea_.width());
            const float ph = static_cast<float>(previewArea_.height());

            Gdiplus::GraphicsPath prevPath;
            addRoundedRectPath(prevPath, px, py, pw, ph, 6.0f * scale);
            Gdiplus::SolidBrush wellBrush(Gdiplus::Color(255, 19, 21, 25));
            g.FillPath(&wellBrush, &prevPath);

            if (img.valid()) {
                const int cacheW = previewArea_.width();
                const int cacheH = previewArea_.height();
                if (!cachedPreviewBmp_ ||
                    cachedPreviewFrame_ != stitcher_.frameCount() ||
                    cachedPreviewW_ != cacheW ||
                    cachedPreviewH_ != cacheH) {
                    cachedPreviewBmp_.reset();
                    auto gdiBmp = gdiplusBitmapFromBuffer(img);
                    auto cache = std::make_unique<Gdiplus::Bitmap>(cacheW, cacheH, PixelFormat32bppPARGB);
                    if (gdiBmp && cache->GetLastStatus() == Gdiplus::Ok) {
                        Gdiplus::Graphics pg(cache.get());
                        pg.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                        pg.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
                        pg.Clear(Gdiplus::Color(0, 0, 0, 0));
                        pg.TranslateTransform(-px, -py);

                        const float innerPad = 6.0f * scale;
                        const float availW = std::max(10.0f, pw - innerPad * 2.0f);
                        const float availH = std::max(10.0f, ph - innerPad * 2.0f);

                        const float fitScale = std::min(
                            availW / static_cast<float>(img.width),
                            availH / static_cast<float>(img.height));

                        if (fitScale >= 0.16f) {
                            const float drawW = static_cast<float>(img.width) * fitScale;
                            const float drawH = static_cast<float>(img.height) * fitScale;
                            const float dx = px + (pw - drawW) * 0.5f;
                            const float dy = py + (ph - drawH) * 0.5f;
                            pg.DrawImage(gdiBmp.get(), Gdiplus::RectF(dx, dy, drawW, drawH));
                        } else {
                            // Very tall stitched image: show readable bottom slice tracking newest content
                            const float widthScale = (availW - 8.0f * scale) / static_cast<float>(img.width);
                            const int visibleSrcH = std::min(img.height, std::max(1, static_cast<int>(availH / std::max(0.05f, widthScale))));
                            const int srcY = img.height - visibleSrcH;
                            const float drawW = static_cast<float>(img.width) * widthScale;
                            const float drawH = static_cast<float>(visibleSrcH) * widthScale;
                            const float dx = px + innerPad;
                            const float dy = py + (ph - drawH) * 0.5f;

                            pg.DrawImage(
                                gdiBmp.get(),
                                Gdiplus::RectF(dx, dy, drawW, drawH),
                                0.0f,
                                static_cast<float>(srcY),
                                static_cast<float>(img.width),
                                static_cast<float>(visibleSrcH),
                                Gdiplus::UnitPixel);

                            // Scrollbar indicator showing proportion of total stitched page
                            const float barX = px + pw - 5.0f * scale;
                            const float thumbRatio = static_cast<float>(visibleSrcH) / static_cast<float>(img.height);
                            const float thumbH = std::max(14.0f * scale, availH * thumbRatio);
                            Gdiplus::SolidBrush thumbBrush(Gdiplus::Color(200, 7, 193, 96));
                            pg.FillRectangle(&thumbBrush, barX, py + innerPad + availH - thumbH, 3.0f * scale, thumbH);
                        }
                        cachedPreviewBmp_ = std::move(cache);
                        cachedPreviewFrame_ = stitcher_.frameCount();
                        cachedPreviewW_ = cacheW;
                        cachedPreviewH_ = cacheH;
                    }
                }
                if (cachedPreviewBmp_) {
                    const Gdiplus::InterpolationMode prevMode = g.GetInterpolationMode();
                    g.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
                    g.DrawImage(cachedPreviewBmp_.get(), previewArea_.left, previewArea_.top, cacheW, cacheH);
                    g.SetInterpolationMode(prevMode);
                }
            }

            Gdiplus::Pen wellPen(Gdiplus::Color(255, 52, 57, 68), 1.0f);
            g.DrawPath(&wellPen, &prevPath);
        }

        // Control buttons
        Gdiplus::StringFormat centerFmt;
        centerFmt.SetAlignment(Gdiplus::StringAlignmentCenter);
        centerFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);

        for (size_t i = 0; i < buttons_.size(); ++i) {
            const PanelButton& btn = buttons_[i];
            const bool hovered = (static_cast<int>(i) == hoverBtn_);

            Gdiplus::Color fillCol(255, 45, 49, 58);
            if (btn.primary) {
                fillCol = hovered ? Gdiplus::Color(255, 16, 210, 108) : Gdiplus::Color(255, 7, 193, 96);
            } else if (btn.accent) {
                fillCol = hovered ? Gdiplus::Color(255, 42, 96, 178) : Gdiplus::Color(255, 34, 82, 156);
            } else if (hovered) {
                fillCol = Gdiplus::Color(255, 62, 67, 79);
            }

            Gdiplus::GraphicsPath btnPath;
            addRoundedRectPath(
                btnPath,
                static_cast<float>(btn.rect.left),
                static_cast<float>(btn.rect.top),
                static_cast<float>(btn.rect.width()),
                static_cast<float>(btn.rect.height()),
                5.0f * scale);
            Gdiplus::SolidBrush btnBrush(fillCol);
            g.FillPath(&btnBrush, &btnPath);

            if (!btn.primary) {
                Gdiplus::Pen btnPen(Gdiplus::Color(255, 70, 76, 88), 1.0f);
                g.DrawPath(&btnPen, &btnPath);
            }

            Gdiplus::RectF textRc(
                static_cast<float>(btn.rect.left),
                static_cast<float>(btn.rect.top),
                static_cast<float>(btn.rect.width()),
                static_cast<float>(btn.rect.height()));
            g.DrawString(btn.label.c_str(), -1, &btnFont, textRc, &centerFmt, &whiteBrush);
        }
    }

    BitBlt(hdc, 0, 0, cw, ch, memDc, 0, 0, SRCCOPY);
    SelectObject(memDc, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDc);
}

void ScrollCaptureController::handlePanelMouseMove(int x, int y) {
    int newHover = -1;
    for (size_t i = 0; i < buttons_.size(); ++i) {
        if (buttons_[i].rect.contains(x, y)) {
            newHover = static_cast<int>(i);
            break;
        }
    }
    if (newHover != hoverBtn_) {
        hoverBtn_ = newHover;
        if (panelHwnd_) {
            InvalidateRect(panelHwnd_, nullptr, FALSE);
        }
    }
}

void ScrollCaptureController::handlePanelClick(int x, int y) {
    int clickedId = 0;
    for (const PanelButton& btn : buttons_) {
        if (btn.rect.contains(x, y)) {
            clickedId = btn.id;
            break;
        }
    }

    if (clickedId == 0) {
        if (panelHwnd_) {
            ReleaseCapture();
            SendMessageW(panelHwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        }
        return;
    }

    switch (clickedId) {
    case kBtnToggleMode:
        autoScroll_ = !autoScroll_;
        paused_ = false;
        reachedBottom_ = false;
        stitcher_.resetUnchangedStreak();
        statusText_ = autoScroll_ ? L"自动滚动中..." : L"手动滚动中(向下滚轮)";
        updatePanelLayout();
        if (panelHwnd_) {
            SetTimer(panelHwnd_, kScrollTimerId, autoScroll_ ? kAutoScrollIntervalMs : kManualPollIntervalMs, nullptr);
            InvalidateRect(panelHwnd_, nullptr, FALSE);
        }
        if (autoScroll_) {
            sendScrollWheel();
        }
        break;

    case kBtnPauseResume:
        paused_ = !paused_;
        if (!paused_) {
            reachedBottom_ = false;
            stitcher_.resetUnchangedStreak();
            statusText_ = autoScroll_ ? L"自动滚动中..." : L"手动滚动中(向下滚轮)";
            if (autoScroll_) {
                sendScrollWheel();
            }
        } else {
            statusText_ = L"已暂停";
        }
        updatePanelLayout();
        if (panelHwnd_) {
            InvalidateRect(panelHwnd_, nullptr, FALSE);
        }
        break;

    case kBtnSave:
        finishWith(ScrollFinishAction::Save);
        break;

    case kBtnPin:
        finishWith(ScrollFinishAction::Pin);
        break;

    case kBtnCancel:
        finishWith(ScrollFinishAction::Cancel);
        break;

    case kBtnFinishCopy:
        finishWith(ScrollFinishAction::Copy);
        break;

    default:
        break;
    }
}

LRESULT CALLBACK ScrollCaptureController::borderWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ScrollCaptureController* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<ScrollCaptureController*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<ScrollCaptureController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_CLOSE:
        if (self) {
            self->finishWith(ScrollFinishAction::Cancel);
        }
        return 0;
    case WM_NCDESTROY:
        if (self && self->borderHwnd_ == hwnd) {
            self->borderHwnd_ = nullptr;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (self) {
            self->paintBorder(hdc);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

LRESULT CALLBACK ScrollCaptureController::panelWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ScrollCaptureController* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<ScrollCaptureController*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<ScrollCaptureController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (!self) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_CLOSE:
        self->finishWith(ScrollFinishAction::Cancel);
        return 0;

    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (self->panelHwnd_ == hwnd) {
            // Destroyed from outside: end the session so the border and timers do not linger
            UnregisterHotKey(hwnd, kHotkeyEscId);
            UnregisterHotKey(hwnd, kHotkeyEnterId);
            UnregisterHotKey(hwnd, kHotkeySaveId);
            self->panelHwnd_ = nullptr;
            self->finishWith(ScrollFinishAction::Cancel);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_SIZE:
        self->updatePanelLayout();
        return 0;

    case WM_TIMER:
        if (wp == kScrollTimerId) {
            self->onTimerTick();
        }
        return 0;

    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = hwnd;
        TrackMouseEvent(&tme);
        self->handlePanelMouseMove(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    }

    case WM_MOUSELEAVE:
        if (self->hoverBtn_ != -1) {
            self->hoverBtn_ = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN:
        self->handlePanelClick(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;

    case WM_HOTKEY:
        if (wp == kHotkeyEscId) {
            self->finishWith(ScrollFinishAction::Cancel);
        } else if (wp == kHotkeyEnterId) {
            self->finishWith(ScrollFinishAction::Copy);
        } else if (wp == kHotkeySaveId) {
            self->finishWith(ScrollFinishAction::Save);
        }
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            self->finishWith(ScrollFinishAction::Cancel);
            return 0;
        }
        if (wp == VK_RETURN) {
            self->finishWith(ScrollFinishAction::Copy);
            return 0;
        }
        if (wp == 'S' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            self->finishWith(ScrollFinishAction::Save);
            return 0;
        }
        break;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        self->paintPanel(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }

    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace qs

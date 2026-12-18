#include "scroll/ImageStitcher.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace justsnip {

namespace {

inline int PixelDiff(const uint8_t* a, const uint8_t* b) {
    return std::abs(static_cast<int>(a[0]) - static_cast<int>(b[0])) +
           std::abs(static_cast<int>(a[1]) - static_cast<int>(b[1])) +
           std::abs(static_cast<int>(a[2]) - static_cast<int>(b[2]));
}

double RowMeanDiff(
    const std::vector<uint8_t>& frameA,
    const std::vector<uint8_t>& frameB,
    int stride,
    int yA,
    int yB,
    int xStart,
    int xEnd,
    int xStep) {
    const uint8_t* rowA = frameA.data() + static_cast<size_t>(yA) * stride;
    const uint8_t* rowB = frameB.data() + static_cast<size_t>(yB) * stride;
    uint64_t sum = 0;
    int samples = 0;
    for (int x = xStart; x < xEnd; x += xStep) {
        const size_t off = static_cast<size_t>(x) * 4;
        sum += static_cast<uint64_t>(PixelDiff(rowA + off, rowB + off));
        ++samples;
    }
    if (samples == 0) return 255.0;
    return static_cast<double>(sum) / (static_cast<double>(samples) * 3.0);
}

double StripTextureEnergy(
    const std::vector<uint8_t>& frame,
    int stride,
    int yTop,
    int stripH,
    int xStart,
    int xEnd,
    int xStep) {
    uint64_t energy = 0;
    int samples = 0;
    for (int y = yTop; y + 1 < yTop + stripH; y += 2) {
        const uint8_t* row0 = frame.data() + static_cast<size_t>(y) * stride;
        const uint8_t* row1 = frame.data() + static_cast<size_t>(y + 1) * stride;
        for (int x = xStart; x + xStep < xEnd; x += xStep) {
            const size_t off = static_cast<size_t>(x) * 4;
            const size_t offR = static_cast<size_t>(x + xStep) * 4;
            energy += static_cast<uint64_t>(PixelDiff(row0 + off, row0 + offR));
            energy += static_cast<uint64_t>(PixelDiff(row0 + off, row1 + off));
            ++samples;
        }
    }
    if (samples == 0) return 0.0;
    return static_cast<double>(energy) / static_cast<double>(samples);
}

double BandMeanDiff(
    const std::vector<uint8_t>& prevFrame,
    const std::vector<uint8_t>& currFrame,
    int stride,
    int prevYStart,
    int currYStart,
    int bandH,
    int xStart,
    int xEnd,
    int xStep,
    int yStep) {
    if (bandH <= 0) return 255.0;
    double total = 0.0;
    int rows = 0;
    for (int dy = 0; dy < bandH; dy += yStep) {
        total += RowMeanDiff(prevFrame, currFrame, stride, prevYStart + dy, currYStart + dy, xStart, xEnd, xStep);
        ++rows;
    }
    return rows > 0 ? (total / rows) : 255.0;
}

// Finds the horizontal column span [outX0, outX1) that actually scrolled,
// automatically excluding static left/right sidebars and right scrollbars.
void DetectActiveScrollColumns(
    const std::vector<uint8_t>& prevFrame,
    const std::vector<uint8_t>& currFrame,
    int width,
    int height,
    int stride,
    int& outX0,
    int& outX1) {
    const int marginL = std::min(6, width / 24);
    const int marginR = std::min(24, width / 10); // Always exclude rightmost scrollbar
    const int usableL = marginL;
    const int usableR = std::max(usableL + 16, width - marginR);
    const int usableW = usableR - usableL;

    const int numCols = std::clamp(usableW / 16, 4, 64);
    const int colW = std::max(1, usableW / numCols);
    const int yStep = std::max(2, height / 90);
    const int xSampleStep = std::max(1, colW / 4);

    std::vector<int> changedCount(static_cast<size_t>(numCols), 0);
    int maxChanged = 0;

    for (int c = 0; c < numCols; ++c) {
        const int cx0 = usableL + c * colW;
        const int cx1 = (c + 1 == numCols) ? usableR : (cx0 + colW);
        int cnt = 0;
        for (int y = 0; y < height; y += yStep) {
            const uint8_t* rA = prevFrame.data() + static_cast<size_t>(y) * stride;
            const uint8_t* rB = currFrame.data() + static_cast<size_t>(y) * stride;
            for (int x = cx0; x < cx1; x += xSampleStep) {
                const size_t off = static_cast<size_t>(x) * 4;
                if (PixelDiff(rA + off, rB + off) > 12) {
                    ++cnt;
                }
            }
        }
        changedCount[static_cast<size_t>(c)] = cnt;
        if (cnt > maxChanged) maxChanged = cnt;
    }

    if (maxChanged < 4) {
        outX0 = usableL;
        outX1 = usableR;
        return;
    }

    // Keep columns with >= 18% of peak scrolling activity, finding the dominant active span
    const int thresh = std::max(2, maxChanged * 18 / 100);
    int firstActive = -1;
    int lastActive = -1;
    for (int c = 0; c < numCols; ++c) {
        if (changedCount[static_cast<size_t>(c)] >= thresh) {
            if (firstActive < 0) firstActive = c;
            lastActive = c;
        }
    }

    if (firstActive < 0 || lastActive <= firstActive) {
        outX0 = usableL;
        outX1 = usableR;
        return;
    }

    outX0 = usableL + firstActive * colW;
    outX1 = (lastActive + 1 == numCols) ? usableR : (usableL + (lastActive + 1) * colW);
    if (outX1 - outX0 < 24) {
        outX0 = usableL;
        outX1 = usableR;
    }
}

struct VerticalActiveBand {
    int cleanTop = 0;
    int cleanBottom = 0;
    bool entireFrameStatic = false;
};

// Detects top sticky headers and bottom floating overlay boxes (e.g. Gemini input pill,
// chat composer, floating action buttons) using per-row motion + frozen vertical-edge contrast.
VerticalActiveBand DetectCleanVerticalBand(
    const std::vector<uint8_t>& prevFrame,
    const std::vector<uint8_t>& currFrame,
    int height,
    int stride,
    int xStart,
    int xEnd) {
    VerticalActiveBand band{};
    band.cleanTop = 0;
    band.cleanBottom = height;

    const int innerW = std::max(1, xEnd - xStart);
    const int xStep = std::max(1, innerW / 120);

    std::vector<float> changedFrac(static_cast<size_t>(height), 0.0f);
    std::vector<float> frozenVertEdgeFrac(static_cast<size_t>(height), 0.0f);

    int totalChangedRows = 0;
    for (int y = 0; y < height; ++y) {
        const uint8_t* rA = prevFrame.data() + static_cast<size_t>(y) * stride;
        const uint8_t* rB = currFrame.data() + static_cast<size_t>(y) * stride;
        const uint8_t* rANext = (y + 1 < height) ? (prevFrame.data() + static_cast<size_t>(y + 1) * stride) : rA;

        int samples = 0;
        int changed = 0;
        int frozenEdge = 0;
        for (int x = xStart; x < xEnd; x += xStep) {
            const size_t off = static_cast<size_t>(x) * 4;
            const int diff = PixelDiff(rA + off, rB + off);
            if (diff > 10) {
                ++changed;
            } else {
                // Vertical gradient ignores continuous vertical borders while catching
                // frozen text, rounded card borders, icons & sticky bars!
                const int vGrad = PixelDiff(rA + off, rANext + off);
                if (vGrad > 24) {
                    ++frozenEdge;
                }
            }
            ++samples;
        }
        const float cf = (samples > 0) ? (static_cast<float>(changed) / static_cast<float>(samples)) : 0.0f;
        const float ff = (samples > 0) ? (static_cast<float>(frozenEdge) / static_cast<float>(samples)) : 0.0f;
        changedFrac[static_cast<size_t>(y)] = cf;
        frozenVertEdgeFrac[static_cast<size_t>(y)] = ff;
        if (cf >= 0.03f) {
            ++totalChangedRows;
        }
    }

    if (totalChangedRows < 4) {
        band.entireFrameStatic = true;
        return band;
    }

    // 1. Top sticky header / titlebar detection (search within top 32% of frame)
    const int maxTopSearch = height * 32 / 100;
    int topObs = 0;
    // First advance across fully static top rows
    while (topObs < maxTopSearch && changedFrac[static_cast<size_t>(topObs)] < 0.03f) {
        ++topObs;
    }
    // Also detect floating top toolbars with frozen horizontal text/borders
    int topFloatingEnd = topObs;
    for (int y = topObs; y < maxTopSearch; ++y) {
        if (frozenVertEdgeFrac[static_cast<size_t>(y)] > 0.055f && changedFrac[static_cast<size_t>(y)] < 0.45f) {
            topFloatingEnd = y + 6;
        }
    }
    if (topFloatingEnd > topObs && topFloatingEnd <= maxTopSearch) {
        topObs = topFloatingEnd;
    }

    // 2. Bottom sticky footer / floating input card detection (search within bottom 42% of frame)
    const int minBottomSearch = height - (height * 42 / 100);
    int botStart = height;
    // Advance upward across fully static bottom rows
    while (botStart > minBottomSearch && changedFrac[static_cast<size_t>(botStart - 1)] < 0.03f) {
        --botStart;
    }
    // Scan upward into the bottom 42% for any frozen floating card (e.g. "问问 Gemini" pill + "↓" button)
    int highestFrozenOverlayY = botStart;
    for (int y = botStart - 1; y >= minBottomSearch; --y) {
        if (frozenVertEdgeFrac[static_cast<size_t>(y)] > 0.045f && changedFrac[static_cast<size_t>(y)] < 0.55f) {
            highestFrozenOverlayY = std::max(minBottomSearch, y - 10);
        }
    }
    botStart = std::min(botStart, highestFrozenOverlayY);

    // Ensure a healthy unobstructed clean middle band remains
    if (botStart - topObs >= std::max(48, height / 3)) {
        band.cleanTop = topObs;
        band.cleanBottom = botStart;
    } else {
        // Fallback: keep safe central 60% unobstructed band
        band.cleanTop = std::min(topObs, height * 20 / 100);
        band.cleanBottom = std::max(botStart, height * 72 / 100);
    }

    return band;
}

} // namespace

void ImageStitcher::Clear() {
    width_ = 0;
    frameHeight_ = 0;
    stride_ = 0;
    frameCount_ = 0;
    canvasPixels_.clear();
    canvasPixels_.shrink_to_fit();
    canvasHeight_ = 0;
    prevOriginY_ = 0;
    prevFrame_.clear();
    prevFrame_.shrink_to_fit();
}

bool ImageStitcher::Begin(int width, int height, const std::vector<uint8_t>& firstFrameBgra, int maxHeight) {
    Clear();
    if (width < 16 || height < 24) {
        return false;
    }
    const size_t expectedBytes = static_cast<size_t>(width) * 4 * height;
    if (firstFrameBgra.size() < expectedBytes) {
        return false;
    }

    width_ = width;
    frameHeight_ = height;
    stride_ = width * 4;
    maxHeight_ = std::max(height, maxHeight);
    frameCount_ = 1;

    prevFrame_.assign(firstFrameBgra.begin(), firstFrameBgra.begin() + expectedBytes);
    canvasPixels_ = prevFrame_;
    canvasHeight_ = height;
    prevOriginY_ = 0;
    return true;
}

StitchResult ImageStitcher::AppendFrame(const std::vector<uint8_t>& currFrameBgra) {
    StitchResult res{};
    if (!IsInitialized()) {
        res.status = StitchStatus::InvalidInput;
        return res;
    }
    const size_t expectedBytes = static_cast<size_t>(stride_) * frameHeight_;
    if (currFrameBgra.size() < expectedBytes) {
        res.status = StitchStatus::InvalidInput;
        return res;
    }
    if (canvasHeight_ >= maxHeight_) {
        res.status = StitchStatus::MaxHeightReached;
        res.totalHeight = canvasHeight_;
        return res;
    }

    // 1. Identify which horizontal columns actually scrolled (automatically skips static sidebars & scrollbar!)
    int xStart = 0;
    int xEnd = width_;
    DetectActiveScrollColumns(prevFrame_, currFrameBgra, width_, frameHeight_, stride_, xStart, xEnd);

    // 2. Identify unobstructed vertical band [cleanTop .. cleanBottom) excluding sticky headers & floating bottom cards
    const VerticalActiveBand vBand = DetectCleanVerticalBand(
        prevFrame_, currFrameBgra, frameHeight_, stride_, xStart, xEnd);

    if (vBand.entireFrameStatic) {
        res.status = StitchStatus::NoChange;
        res.totalHeight = canvasHeight_;
        return res;
    }

    const int cleanTop = vBand.cleanTop;
    const int cleanBottom = vBand.cleanBottom;
    const int cleanH = cleanBottom - cleanTop;
    if (cleanH < 28) {
        res.status = StitchStatus::OverlapLost;
        res.totalHeight = canvasHeight_;
        return res;
    }

    const int innerW = std::max(1, xEnd - xStart);
    const int coarseXStep = std::max(1, innerW / 110);
    const int fineXStep = std::max(1, innerW / 220);

    // 3. Pick highest-texture template strip inside prevFrame_'s clean unobstructed moving band
    const int templateH = std::clamp(cleanH / 4, 20, 60);
    const int searchMinTop = cleanTop + cleanH / 4;
    const int searchMaxTop = cleanBottom - templateH;
    int bestTemplateTop = searchMaxTop;
    double bestScore = -1.0;

    const int scanStep = std::max(4, templateH / 4);
    for (int candTop = searchMaxTop; candTop >= searchMinTop; candTop -= scanStep) {
        const double tex = StripTextureEnergy(prevFrame_, stride_, candTop, templateH, xStart, xEnd, coarseXStep);
        const double posWeight = 0.72 + 0.28 * static_cast<double>(candTop - searchMinTop) /
                                            static_cast<double>(std::max(1, searchMaxTop - searchMinTop));
        const double score = tex * posWeight;
        if (score > bestScore) {
            bestScore = score;
            bestTemplateTop = candTop;
        }
    }

    if (bestScore < 1.5) {
        for (int candTop = searchMinTop; candTop >= cleanTop + 4; candTop -= scanStep) {
            const double tex = StripTextureEnergy(prevFrame_, stride_, candTop, templateH, xStart, xEnd, coarseXStep);
            if (tex > bestScore) {
                bestScore = tex;
                bestTemplateTop = candTop;
            }
        }
    }

    const int templateMaxShift = bestTemplateTop - cleanTop;
    if (templateMaxShift < 1) {
        res.status = StitchStatus::OverlapLost;
        res.totalHeight = canvasHeight_;
        return res;
    }

    // 4. Stage 1: Coarse search over all downward shifts dy in [1 .. templateMaxShift]
    std::vector<std::pair<double, int>> candidates;
    candidates.reserve(static_cast<size_t>(templateMaxShift));
    const int coarseYStep = std::max(1, templateH / 14);
    for (int dy = 1; dy <= templateMaxShift; ++dy) {
        const double mad = BandMeanDiff(
            prevFrame_, currFrameBgra, stride_,
            bestTemplateTop, bestTemplateTop - dy, templateH,
            xStart, xEnd, coarseXStep, coarseYStep);
        candidates.emplace_back(mad, dy);
    }

    const size_t topK = std::min<size_t>(6, candidates.size());
    std::partial_sort(candidates.begin(), candidates.begin() + topK, candidates.end());

    // 5. Stage 2: Fine full-overlap 2D verification strictly inside clean moving band & active columns
    int bestDy = 0;
    double bestFineMad = std::numeric_limits<double>::max();
    for (size_t i = 0; i < topK; ++i) {
        const int dy = candidates[i].second;
        const int overlapH = cleanH - dy;
        if (overlapH < 16) continue;
        const int fineYStep = std::max(1, overlapH / 80);
        const double fullMad = BandMeanDiff(
            prevFrame_, currFrameBgra, stride_,
            cleanTop + dy, cleanTop, overlapH,
            xStart, xEnd, fineXStep, fineYStep);
        if (fullMad < bestFineMad) {
            bestFineMad = fullMad;
            bestDy = dy;
        }
    }

    const int zeroYStep = std::max(1, cleanH / 80);
    const double zeroMad = BandMeanDiff(
        prevFrame_, currFrameBgra, stride_,
        cleanTop, cleanTop, cleanH,
        xStart, xEnd, fineXStep, zeroYStep);

    constexpr double kMaxAcceptedMad = 11.5;
    if (bestDy <= 0 || bestFineMad > kMaxAcceptedMad) {
        res.status = StitchStatus::OverlapLost;
        res.totalHeight = canvasHeight_;
        res.matchError = bestFineMad;
        return res;
    }
    if (zeroMad <= 1.2 && bestFineMad >= zeroMad * 0.95) {
        res.status = StitchStatus::NoChange;
        res.totalHeight = canvasHeight_;
        res.matchError = zeroMad;
        return res;
    }

    // 6. HIGH-SEAM OVERWRITE COMPOSITING (WeChat-grade floating-overlay elimination!):
    // Place the stitch seam right at the top of the clean moving zone (`seamInCurr = cleanTop + smallPad`).
    // Everything below `prevOriginY_ + bestDy + seamInCurr` on `canvas_` is OVERWRITTEN by `currFrame[seamInCurr..H)`,
    // completely erasing any floating bottom input box ("问问 Gemini"), floating "↓" button,
    // or bottom-left static profile bar from previous frames so they appear ONLY ONCE at the very bottom!
    const int maxNewRows = std::max(0, maxHeight_ - canvasHeight_);
    const int effectiveDy = std::min(bestDy, maxNewRows);
    if (effectiveDy <= 0) {
        res.status = StitchStatus::MaxHeightReached;
        res.totalHeight = canvasHeight_;
        return res;
    }

    const int topFeatherPad = std::min(12, std::max(0, (cleanH - bestDy) / 6));
    const int seamInCurr = std::clamp(cleanTop + topFeatherPad, cleanTop, std::max(cleanTop, cleanBottom - 4));
    const int seamInCanvas = prevOriginY_ + bestDy + seamInCurr;
    const int newCanvasHeight = prevOriginY_ + effectiveDy + frameHeight_;
    const int rowsToCopyFromCurr = std::min(newCanvasHeight - seamInCanvas, frameHeight_ - seamInCurr);

    if (seamInCanvas < 0 || seamInCanvas > canvasHeight_ || rowsToCopyFromCurr <= 0) {
        res.status = StitchStatus::OverlapLost;
        res.totalHeight = canvasHeight_;
        return res;
    }

    canvasPixels_.resize(static_cast<size_t>(newCanvasHeight) * stride_);
    std::memcpy(
        canvasPixels_.data() + static_cast<size_t>(seamInCanvas) * stride_,
        currFrameBgra.data() + static_cast<size_t>(seamInCurr) * stride_,
        static_cast<size_t>(rowsToCopyFromCurr) * stride_);

    canvasHeight_ = newCanvasHeight;
    prevOriginY_ += effectiveDy;
    prevFrame_.assign(currFrameBgra.begin(), currFrameBgra.begin() + expectedBytes);
    ++frameCount_;

    res.status = (canvasHeight_ >= maxHeight_) ? StitchStatus::MaxHeightReached : StitchStatus::Appended;
    res.addedRows = effectiveDy;
    res.totalHeight = canvasHeight_;
    res.matchError = bestFineMad;
    return res;
}

bool ImageStitcher::BuildFinalImage(RenderedSelection& outImage) const {
    outImage = {};
    if (!IsInitialized()) {
        return false;
    }

    outImage.width = width_;
    outImage.height = canvasHeight_;
    outImage.stride = stride_;
    outImage.pixels = canvasPixels_;

    uint32_t* px = reinterpret_cast<uint32_t*>(outImage.pixels.data());
    const size_t count = static_cast<size_t>(width_) * canvasHeight_;
    for (size_t i = 0; i < count; ++i) {
        px[i] |= 0xFF000000u;
    }
    return true;
}

bool ImageStitcher::BuildTailPreviewBgra(int maxPreviewHeight, RenderedSelection& outPreview) const {
    outPreview = {};
    if (!IsInitialized() || maxPreviewHeight <= 0) {
        return false;
    }

    const int srcH = std::min(canvasHeight_, maxPreviewHeight);
    const int srcStartY = canvasHeight_ - srcH;

    outPreview.width = width_;
    outPreview.height = srcH;
    outPreview.stride = stride_;
    outPreview.pixels.resize(static_cast<size_t>(stride_) * srcH);
    std::memcpy(
        outPreview.pixels.data(),
        canvasPixels_.data() + static_cast<size_t>(srcStartY) * stride_,
        static_cast<size_t>(stride_) * srcH);
    return true;
}

} // namespace justsnip

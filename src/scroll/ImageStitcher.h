#pragma once

#include "export/ImageExporter.h"

#include <cstdint>
#include <vector>

namespace justsnip {

enum class StitchStatus {
    Appended,
    NoChange,
    OverlapLost,
    MaxHeightReached,
    InvalidInput
};

struct StitchResult {
    StitchStatus status = StitchStatus::InvalidInput;
    int addedRows = 0;
    int totalHeight = 0;
    double matchError = 0.0;
};

class ImageStitcher {
public:
    static constexpr int kDefaultMaxHeight = 28000;

    void Clear();
    bool Begin(int width, int height, const std::vector<uint8_t>& firstFrameBgra, int maxHeight = kDefaultMaxHeight);
    StitchResult AppendFrame(const std::vector<uint8_t>& currFrameBgra);

    // Produces the final composited BGRA image (seamless body, sticky headers/footers & floating overlays once).
    bool BuildFinalImage(RenderedSelection& outImage) const;

    // Builds a tail preview strip of the stitched canvas for real-time UI feedback.
    bool BuildTailPreviewBgra(int maxPreviewHeight, RenderedSelection& outPreview) const;

    bool IsInitialized() const { return width_ > 0 && frameHeight_ > 0 && !canvasPixels_.empty(); }
    int Width() const { return width_; }
    int FrameHeight() const { return frameHeight_; }
    int CurrentTotalHeight() const { return canvasHeight_; }
    int FrameCount() const { return frameCount_; }

private:
    int width_ = 0;
    int frameHeight_ = 0;
    int stride_ = 0;
    int maxHeight_ = kDefaultMaxHeight;
    int frameCount_ = 0;

    // Running complete stitched canvas; row `prevOriginY_` maps to row 0 of `prevFrame_`.
    std::vector<uint8_t> canvasPixels_;
    int canvasHeight_ = 0;
    int prevOriginY_ = 0;

    std::vector<uint8_t> prevFrame_;
};

} // namespace justsnip

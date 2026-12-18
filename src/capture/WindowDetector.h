#pragma once

#include <windows.h>
#include <vector>

namespace justsnip {

struct DetectedWindow {
    HWND hwnd = nullptr;
    RECT visualBounds{};            // Overlay-local physical pixel coordinates
    std::vector<RECT> childRegions; // Meaningful visible sub-window regions inside visualBounds
};

class WindowDetector {
public:
    // Snapshots visible top-level windows & child regions in exact Z-Order.
    // Must be called BEFORE showing the screenshot overlay.
    void CaptureSnapshot(
        int virtualOriginX,
        int virtualOriginY,
        int virtualWidth,
        int virtualHeight,
        const std::vector<RECT>& monitorRects);

    // Finds the best matching window or sub-region at overlay-local coordinates (x, y).
    RECT HitTest(int x, int y, bool preferChildRegion = true) const;

    // Directly loads synthetic windows for automated testing.
    void SetSnapshotForTesting(
        std::vector<DetectedWindow> windows,
        std::vector<RECT> monitorRects,
        int virtualWidth,
        int virtualHeight);

    void Clear();

private:
    std::vector<DetectedWindow> windows_;
    std::vector<RECT> monitorRects_;
    int virtualWidth_ = 0;
    int virtualHeight_ = 0;
};

} // namespace justsnip

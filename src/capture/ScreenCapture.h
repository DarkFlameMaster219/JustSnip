#pragma once

#include <windows.h>
#include <cstdint>
#include <vector>

namespace justsnip {

struct PixelRgb {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

struct CapturedFrame {
    int originX = 0;
    int originY = 0;
    int width = 0;
    int height = 0;
    int stride = 0;
    std::vector<uint8_t> pixels;       // Top-down 32-bit BGRA (alpha = 255)
    std::vector<uint8_t> mosaicPixels; // Lazily computed pixelated BGRA
    int mosaicBlockSize = 0;
    std::vector<RECT> monitorRects;    // Overlay-local monitor bounds

    bool IsValid() const {
        return width > 0 && height > 0 && pixels.size() == static_cast<size_t>(stride) * height;
    }

    PixelRgb SamplePixel(int x, int y) const;
    void EnsureMosaic(int blockSize = 12);
    RECT FindMonitorRectAt(int x, int y) const;
    void Clear();
};

class ScreenCapture {
public:
    // Captures the entire virtual desktop (all monitors) in physical pixels.
    static bool CaptureVirtualScreen(CapturedFrame& outFrame);

    // Helper for unit testing / synthetic frame creation.
    static void GenerateMosaicBuffer(
        const std::vector<uint8_t>& srcBgra,
        int width,
        int height,
        int blockSize,
        std::vector<uint8_t>& dstBgra);
};

} // namespace justsnip

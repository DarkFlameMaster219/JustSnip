#include "capture/ScreenCapture.h"

#include <algorithm>
#include <cstring>

namespace justsnip {

namespace {

struct MonitorEnumContext {
    int originX;
    int originY;
    std::vector<RECT>* rects;
};

BOOL CALLBACK EnumMonitorsProc(HMONITOR /*hMon*/, HDC /*hdc*/, LPRECT lprcMonitor, LPARAM dwData) {
    auto* ctx = reinterpret_cast<MonitorEnumContext*>(dwData);
    if (lprcMonitor && ctx && ctx->rects) {
        RECT localRect{};
        localRect.left = lprcMonitor->left - ctx->originX;
        localRect.top = lprcMonitor->top - ctx->originY;
        localRect.right = lprcMonitor->right - ctx->originX;
        localRect.bottom = lprcMonitor->bottom - ctx->originY;
        ctx->rects->push_back(localRect);
    }
    return TRUE;
}

} // namespace

PixelRgb CapturedFrame::SamplePixel(int x, int y) const {
    if (!IsValid()) {
        return {};
    }
    x = std::clamp(x, 0, width - 1);
    y = std::clamp(y, 0, height - 1);
    const size_t idx = static_cast<size_t>(y) * stride + static_cast<size_t>(x) * 4;
    return PixelRgb{pixels[idx + 2], pixels[idx + 1], pixels[idx + 0]};
}

void CapturedFrame::EnsureMosaic(int blockSize) {
    if (!IsValid()) {
        return;
    }
    blockSize = std::max(4, blockSize);
    if (!mosaicPixels.empty() && mosaicBlockSize == blockSize) {
        return;
    }
    ScreenCapture::GenerateMosaicBuffer(pixels, width, height, blockSize, mosaicPixels);
    mosaicBlockSize = blockSize;
}

RECT CapturedFrame::FindMonitorRectAt(int x, int y) const {
    POINT pt{x, y};
    for (const RECT& rc : monitorRects) {
        if (PtInRect(&rc, pt)) {
            return rc;
        }
    }
    return RECT{0, 0, width, height};
}

void CapturedFrame::Clear() {
    originX = 0;
    originY = 0;
    width = 0;
    height = 0;
    stride = 0;
    pixels.clear();
    pixels.shrink_to_fit();
    mosaicPixels.clear();
    mosaicPixels.shrink_to_fit();
    mosaicBlockSize = 0;
    monitorRects.clear();
}

bool ScreenCapture::CaptureVirtualScreen(CapturedFrame& outFrame) {
    outFrame.Clear();

    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) {
        return false;
    }

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) {
        return false;
    }

    HDC memDc = CreateCompatibleDC(screenDc);
    if (!memDc) {
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = vw;
    bmi.bmiHeader.biHeight = -vh; // Top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (!dib || !dibBits) {
        DeleteDC(memDc);
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    HGDIOBJ oldObj = SelectObject(memDc, dib);
    const BOOL ok = BitBlt(memDc, 0, 0, vw, vh, screenDc, vx, vy, SRCCOPY | CAPTUREBLT);

    if (ok) {
        outFrame.originX = vx;
        outFrame.originY = vy;
        outFrame.width = vw;
        outFrame.height = vh;
        outFrame.stride = vw * 4;
        const size_t totalBytes = static_cast<size_t>(outFrame.stride) * vh;
        outFrame.pixels.resize(totalBytes);
        std::memcpy(outFrame.pixels.data(), dibBits, totalBytes);

        // Ensure alpha channel is 0xFF so Direct2D and WIC treat pixels as fully opaque.
        uint32_t* px = reinterpret_cast<uint32_t*>(outFrame.pixels.data());
        const size_t count = static_cast<size_t>(vw) * vh;
        for (size_t i = 0; i < count; ++i) {
            px[i] |= 0xFF000000u;
        }

        MonitorEnumContext monCtx{vx, vy, &outFrame.monitorRects};
        EnumDisplayMonitors(nullptr, nullptr, EnumMonitorsProc, reinterpret_cast<LPARAM>(&monCtx));
        if (outFrame.monitorRects.empty()) {
            outFrame.monitorRects.push_back(RECT{0, 0, vw, vh});
        }
    }

    SelectObject(memDc, oldObj);
    DeleteObject(dib);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);

    return ok != FALSE;
}

void ScreenCapture::GenerateMosaicBuffer(
    const std::vector<uint8_t>& srcBgra,
    int width,
    int height,
    int blockSize,
    std::vector<uint8_t>& dstBgra) {
    if (width <= 0 || height <= 0 || blockSize <= 1) {
        dstBgra = srcBgra;
        return;
    }

    const int stride = width * 4;
    if (srcBgra.size() < static_cast<size_t>(stride) * height) {
        return;
    }

    dstBgra.resize(static_cast<size_t>(stride) * height);

    for (int by = 0; by < height; by += blockSize) {
        const int yEnd = std::min(by + blockSize, height);
        for (int bx = 0; bx < width; bx += blockSize) {
            const int xEnd = std::min(bx + blockSize, width);

            uint64_t sumB = 0;
            uint64_t sumG = 0;
            uint64_t sumR = 0;
            uint64_t count = 0;

            for (int y = by; y < yEnd; ++y) {
                const uint8_t* row = srcBgra.data() + static_cast<size_t>(y) * stride;
                for (int x = bx; x < xEnd; ++x) {
                    const size_t off = static_cast<size_t>(x) * 4;
                    sumB += row[off + 0];
                    sumG += row[off + 1];
                    sumR += row[off + 2];
                    ++count;
                }
            }

            const uint8_t avgB = static_cast<uint8_t>(sumB / count);
            const uint8_t avgG = static_cast<uint8_t>(sumG / count);
            const uint8_t avgR = static_cast<uint8_t>(sumR / count);
            const uint32_t packed = static_cast<uint32_t>(avgB) |
                                    (static_cast<uint32_t>(avgG) << 8) |
                                    (static_cast<uint32_t>(avgR) << 16) |
                                    0xFF000000u;

            for (int y = by; y < yEnd; ++y) {
                uint32_t* dstRow = reinterpret_cast<uint32_t*>(dstBgra.data() + static_cast<size_t>(y) * stride);
                for (int x = bx; x < xEnd; ++x) {
                    dstRow[x] = packed;
                }
            }
        }
    }
}

} // namespace justsnip

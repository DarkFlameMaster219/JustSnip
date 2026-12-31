#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace justsnip {

struct QrCodeItem {
    std::wstring text;
    bool isUrl = false;
    int version = 0;
    int eccLevel = 0;
    POINT corners[4]{};
};

class QrDecoder {
public:
    // Offline multi-pass QR code recognition directly from RAM BGRA pixels (zero disk I/O).
    // Handles quiet-zone padding, dark-mode inversion, local adaptive thresholding,
    // 2x bilinear upscale for tiny QR codes, mirrored QR codes, and multi-QR deduplication.
    static bool DecodeBgra(
        const std::vector<uint8_t>& bgraPixels,
        int width,
        int height,
        std::vector<QrCodeItem>& outItems);

    // Returns true ONLY for safe http:// or https:// web URLs with a non-empty host
    // and no embedded whitespace or control characters.
    static bool IsWebUrl(const std::wstring& text);
};

} // namespace justsnip

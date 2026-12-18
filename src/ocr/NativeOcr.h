#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace justsnip {

class NativeOcr {
public:
    // Offline OCR using Windows 10/11 built-in Windows.Media.Ocr directly from RAM BGRA pixels.
    // Intended to be invoked on a background worker thread.
    static bool RecognizeBgra(
        const std::vector<uint8_t>& bgraPixels,
        int width,
        int height,
        std::wstring& outText,
        std::wstring& outError);
};

} // namespace justsnip

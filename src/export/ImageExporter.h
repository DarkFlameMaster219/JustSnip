#pragma once

#include "annotation/AnnotationTypes.h"
#include "capture/ScreenCapture.h"

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace justsnip {

struct RenderedSelection {
    int width = 0;
    int height = 0;
    int stride = 0;
    std::vector<uint8_t> pixels; // Top-down 32-bit BGRA (alpha = 255)

    bool IsValid() const {
        return width > 0 && height > 0 && pixels.size() == static_cast<size_t>(stride) * height;
    }
};

enum class ImageFileFormat {
    Png = 1,
    Jpeg = 2,
    Bmp = 3
};

class ImageExporter {
public:
    // Offscreen-renders the cropped capture + all vector annotations into memory (zero disk I/O).
    static bool RenderSelection(
        const CapturedFrame& frame,
        const std::vector<Annotation>& annotations,
        const RECT& selectionRect,
        RenderedSelection& outRendered);

    // Encodes an in-memory RenderedSelection into PNG bytes in RAM.
    static bool EncodeToPngBytes(
        const RenderedSelection& image,
        std::vector<uint8_t>& outPngBytes);

    // Encodes an in-memory RenderedSelection into a universal bottom-up 32-bit BI_RGB CF_DIB payload.
    static bool BuildDibBytes(
        const RenderedSelection& image,
        std::vector<uint8_t>& outDibBytes);

    // Writes BOTH CF_DIB and "PNG" formats to the Windows clipboard in RAM (never writes to disk).
    static bool CopyToClipboard(HWND ownerWindow, const RenderedSelection& image);

    // Opens native Windows Save As dialog and writes encoded image ONLY when confirmed.
    static bool SaveWithDialog(HWND ownerWindow, const RenderedSelection& image);

    // Saves directly to a specified file path (also used by unit tests).
    static bool SaveToPath(
        const RenderedSelection& image,
        const std::wstring& filePath,
        ImageFileFormat format);
};

} // namespace justsnip

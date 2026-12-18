#pragma once

#include <windows.h>
#include <string>

namespace justsnip {

class OcrResultDialog {
public:
    // Shows a lightweight floating OCR result window with selectable text & one-click copy.
    static void Show(HINSTANCE hInstance, HWND ownerWindow, const std::wstring& text);
};

} // namespace justsnip

#pragma once

#include "qr/QrDecoder.h"
#include <windows.h>
#include <vector>

namespace justsnip {

class QrResultDialog {
public:
    // Shows a lightweight floating QR code result window with selectable text,
    // optional multi-QR switcher, one-click Copy, and safe http/https Open Link button.
    static void Show(HINSTANCE hInstance, HWND ownerWindow, const std::vector<QrCodeItem>& items);
};

} // namespace justsnip

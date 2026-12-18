#pragma once

#include "app/Config.h"
#include <windows.h>
#include <functional>

namespace justsnip {

class SettingsDialog {
public:
    // Callback returns true if new hotkey was successfully registered; false if occupied.
    using ApplyCallback = std::function<bool(const AppConfig& newConfig)>;

    static void Show(
        HINSTANCE hInstance,
        HWND ownerWindow,
        const AppConfig& currentConfig,
        ApplyCallback onApply);
};

} // namespace justsnip

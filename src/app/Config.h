#pragma once

#include <windows.h>
#include <string>

namespace justsnip {

struct AppConfig {
    UINT hotkeyModifiers = MOD_CONTROL | MOD_ALT; // Default: Ctrl + Alt + A
    UINT hotkeyVk = 'A';
    bool autoStart = false;
};

class ConfigStore {
public:
    static AppConfig Load();
    static bool Save(const AppConfig& cfg);

    static bool IsAutoStartEnabled();
    static bool SetAutoStartEnabled(bool enable);

    static std::wstring FormatHotkey(UINT modifiers, UINT vk);
    static std::wstring GetConfigFilePath();
};

} // namespace justsnip

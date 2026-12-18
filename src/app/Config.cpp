#include "app/Config.h"

#include <shlobj.h>
#include <cstdio>

namespace justsnip {

namespace {

constexpr wchar_t kRunRegKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValueName[] = L"JustSnip";

std::wstring VkToName(UINT vk) {
    if (vk >= 'A' && vk <= 'Z') {
        return std::wstring(1, static_cast<wchar_t>(vk));
    }
    if (vk >= '0' && vk <= '9') {
        return std::wstring(1, static_cast<wchar_t>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        return L"F" + std::to_wstring(vk - VK_F1 + 1);
    }
    switch (vk) {
        case VK_SNAPSHOT: return L"PrintScreen";
        case VK_SPACE:    return L"Space";
        case VK_INSERT:   return L"Insert";
        case VK_DELETE:   return L"Delete";
        case VK_HOME:     return L"Home";
        case VK_END:      return L"End";
        case VK_PRIOR:    return L"PageUp";
        case VK_NEXT:     return L"PageDown";
        case VK_OEM_3:    return L"`";
        case VK_OEM_MINUS: return L"-";
        case VK_OEM_PLUS: return L"=";
        default: break;
    }

    const UINT scanCode = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    wchar_t name[64]{};
    if (scanCode != 0 && GetKeyNameTextW(static_cast<LONG>(scanCode << 16), name, 64) > 0) {
        return name;
    }
    wchar_t hex[16]{};
    std::swprintf(hex, std::size(hex), L"VK_%02X", vk);
    return hex;
}

} // namespace

std::wstring ConfigStore::GetConfigFilePath() {
    PWSTR appData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        dir = std::wstring(appData) + L"\\JustSnip";
        CoTaskMemFree(appData);
    } else {
        dir = L".";
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\config.ini";
}

AppConfig ConfigStore::Load() {
    AppConfig cfg{};
    const std::wstring path = GetConfigFilePath();
    cfg.hotkeyModifiers = GetPrivateProfileIntW(L"Hotkey", L"Modifiers", MOD_CONTROL | MOD_ALT, path.c_str());
    cfg.hotkeyVk = GetPrivateProfileIntW(L"Hotkey", L"VirtualKey", 'A', path.c_str());
    if (cfg.hotkeyVk == 0) {
        cfg.hotkeyModifiers = MOD_CONTROL | MOD_ALT;
        cfg.hotkeyVk = 'A';
    }
    cfg.autoStart = IsAutoStartEnabled();
    return cfg;
}

bool ConfigStore::Save(const AppConfig& cfg) {
    const std::wstring path = GetConfigFilePath();
    const std::wstring modStr = std::to_wstring(cfg.hotkeyModifiers);
    const std::wstring vkStr = std::to_wstring(cfg.hotkeyVk);
    const BOOL ok1 = WritePrivateProfileStringW(L"Hotkey", L"Modifiers", modStr.c_str(), path.c_str());
    const BOOL ok2 = WritePrivateProfileStringW(L"Hotkey", L"VirtualKey", vkStr.c_str(), path.c_str());
    SetAutoStartEnabled(cfg.autoStart);
    return ok1 && ok2;
}

bool ConfigStore::IsAutoStartEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    const LONG res = RegQueryValueExW(hKey, kRunValueName, nullptr, &type, nullptr, &size);
    RegCloseKey(hKey);
    return res == ERROR_SUCCESS && type == REG_SZ && size > sizeof(wchar_t);
}

bool ConfigStore::SetAutoStartEnabled(bool enable) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    LONG res = ERROR_SUCCESS;
    if (enable) {
        wchar_t exePath[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        const std::wstring quoted = std::wstring(L"\"") + exePath + L"\"";
        res = RegSetValueExW(
            hKey,
            kRunValueName,
            0,
            REG_SZ,
            reinterpret_cast<const BYTE*>(quoted.c_str()),
            static_cast<DWORD>((quoted.size() + 1) * sizeof(wchar_t)));
    } else {
        res = RegDeleteValueW(hKey, kRunValueName);
        if (res == ERROR_FILE_NOT_FOUND) {
            res = ERROR_SUCCESS;
        }
    }
    RegCloseKey(hKey);
    return res == ERROR_SUCCESS;
}

std::wstring ConfigStore::FormatHotkey(UINT modifiers, UINT vk) {
    std::wstring out;
    if (modifiers & MOD_CONTROL) out += L"Ctrl + ";
    if (modifiers & MOD_ALT)     out += L"Alt + ";
    if (modifiers & MOD_SHIFT)   out += L"Shift + ";
    if (modifiers & MOD_WIN)     out += L"Win + ";
    out += VkToName(vk);
    return out;
}

} // namespace justsnip

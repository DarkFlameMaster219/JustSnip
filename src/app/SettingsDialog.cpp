#include "app/SettingsDialog.h"
#include "resource.h"

#include <commctrl.h>

namespace justsnip {

namespace {

constexpr wchar_t kSettingsClassName[] = L"JustSnip_Settings_WndClass";
HWND g_activeSettingsHwnd = nullptr;

struct SettingsState {
    AppConfig pendingConfig{};
    SettingsDialog::ApplyCallback onApply;
    HWND hotkeyEdit = nullptr;
    HWND chkAutoStart = nullptr;
    HWND lblStatus = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
};

bool IsModifierVk(WPARAM vk) {
    return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_LWIN || vk == VK_RWIN;
}

LRESULT CALLBACK HotkeyRecorderProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData) {
    auto* st = reinterpret_cast<SettingsState*>(dwRefData);
    if (st && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
        if (wParam == VK_TAB) {
            return DefSubclassProc(hwnd, msg, wParam, lParam);
        }
        if (wParam == VK_ESCAPE) {
            return 0;
        }
        if (IsModifierVk(wParam)) {
            return 0;
        }

        UINT mods = 0;
        if (GetKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
        if (GetKeyState(VK_MENU) & 0x8000)    mods |= MOD_ALT;
        if (GetKeyState(VK_SHIFT) & 0x8000)   mods |= MOD_SHIFT;

        const bool isFunctionOrSpecial =
            (wParam >= VK_F1 && wParam <= VK_F24) || wParam == VK_SNAPSHOT;
        if (mods == 0 && !isFunctionOrSpecial) {
            SetWindowTextW(st->lblStatus, L"请至少搭配 Ctrl / Alt / Shift 或使用 F1~F12 功能键");
            return 0;
        }

        st->pendingConfig.hotkeyModifiers = mods;
        st->pendingConfig.hotkeyVk = static_cast<UINT>(wParam);
        const std::wstring formatted = ConfigStore::FormatHotkey(mods, static_cast<UINT>(wParam));
        SetWindowTextW(hwnd, formatted.c_str());
        SetWindowTextW(st->lblStatus, L"点击“保存应用”以生效");
        return 0;
    }
    if (msg == WM_CHAR || msg == WM_SYSCHAR) {
        return 0; // Suppress beep and raw char typing
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<SettingsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = reinterpret_cast<SettingsState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            return TRUE;
        }

        case WM_CREATE: {
            if (!st) return -1;
            const UINT dpi = GetDpiForWindow(hwnd);
            auto S = [dpi](int px) { return MulDiv(px, static_cast<int>(dpi), 96); };

            st->font = CreateFontW(
                -S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
            st->boldFont = CreateFontW(
                -S(15), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

            HWND lblTitle = CreateWindowExW(
                0, L"STATIC", L"全局截图快捷键（点击输入框后直接按下新组合键）：",
                WS_CHILD | WS_VISIBLE, S(20), S(18), S(360), S(22), hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lblTitle, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);

            const std::wstring curHk = ConfigStore::FormatHotkey(
                st->pendingConfig.hotkeyModifiers, st->pendingConfig.hotkeyVk);
            st->hotkeyEdit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", curHk.c_str(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_CENTER | ES_READONLY,
                S(20), S(46), S(230), S(30), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_HOTKEY_BOX)), nullptr, nullptr);
            SendMessageW(st->hotkeyEdit, WM_SETFONT, reinterpret_cast<WPARAM>(st->boldFont), TRUE);
            SetWindowSubclass(st->hotkeyEdit, HotkeyRecorderProc, 1, reinterpret_cast<DWORD_PTR>(st));

            HWND btnReset = CreateWindowExW(
                0, L"BUTTON", L"恢复默认",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                S(260), S(46), S(96), S(30), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_RESET_HOTKEY)), nullptr, nullptr);
            SendMessageW(btnReset, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);

            st->chkAutoStart = CreateWindowExW(
                0, L"BUTTON", L"开机自动启动 JustSnip（静默驻留托盘）",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                S(20), S(92), S(336), S(24), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CHK_AUTOSTART)), nullptr, nullptr);
            SendMessageW(st->chkAutoStart, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            SendMessageW(st->chkAutoStart, BM_SETCHECK, st->pendingConfig.autoStart ? BST_CHECKED : BST_UNCHECKED, 0);

            st->lblStatus = CreateWindowExW(
                0, L"STATIC", L"截图默认仅存入剪贴板（不写硬盘），按 Ctrl+S 可另存为",
                WS_CHILD | WS_VISIBLE, S(20), S(124), S(350), S(22), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_STATIC_HINT)), nullptr, nullptr);
            SendMessageW(st->lblStatus, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);

            HWND btnSave = CreateWindowExW(
                0, L"BUTTON", L"保存应用",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                S(180), S(160), S(86), S(32), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), nullptr, nullptr);
            SendMessageW(btnSave, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);

            HWND btnCancel = CreateWindowExW(
                0, L"BUTTON", L"取消",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                S(274), S(160), S(82), S(32), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), nullptr, nullptr);
            SendMessageW(btnCancel, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);

            return 0;
        }

        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            if (!st) break;
            if (id == IDC_BTN_RESET_HOTKEY) {
                st->pendingConfig.hotkeyModifiers = MOD_CONTROL | MOD_ALT;
                st->pendingConfig.hotkeyVk = 'A';
                const std::wstring txt = ConfigStore::FormatHotkey(
                    st->pendingConfig.hotkeyModifiers, st->pendingConfig.hotkeyVk);
                SetWindowTextW(st->hotkeyEdit, txt.c_str());
                SetWindowTextW(st->lblStatus, L"已恢复默认快捷键 Ctrl + Alt + A");
                return 0;
            }
            if (id == IDOK) {
                st->pendingConfig.autoStart =
                    (SendMessageW(st->chkAutoStart, BM_GETCHECK, 0, 0) == BST_CHECKED);
                if (st->onApply && !st->onApply(st->pendingConfig)) {
                    SetWindowTextW(st->lblStatus, L"快捷键已被其它程序占用，请换一个组合键！");
                    return 0;
                }
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDCANCEL) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_NCDESTROY:
            if (g_activeSettingsHwnd == hwnd) {
                g_activeSettingsHwnd = nullptr;
            }
            if (st) {
                if (st->hotkeyEdit) {
                    RemoveWindowSubclass(st->hotkeyEdit, HotkeyRecorderProc, 1);
                }
                if (st->font) DeleteObject(st->font);
                if (st->boldFont) DeleteObject(st->boldFont);
                delete st;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            }
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void SettingsDialog::Show(
    HINSTANCE hInstance,
    HWND ownerWindow,
    const AppConfig& currentConfig,
    ApplyCallback onApply) {
    if (g_activeSettingsHwnd && IsWindow(g_activeSettingsHwnd)) {
        SetForegroundWindow(g_activeSettingsHwnd);
        return;
    }

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SettingsWndProc;
        wc.hInstance = hInstance;
        wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = kSettingsClassName;
        RegisterClassExW(&wc);
        registered = true;
    }

    auto* st = new SettingsState{};
    st->pendingConfig = currentConfig;
    st->onApply = std::move(onApply);

    const UINT dpi = GetDpiForSystem();
    auto S = [dpi](int px) { return MulDiv(px, static_cast<int>(dpi), 96); };
    const int winW = S(396);
    const int winH = S(246);

    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR hMon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - winW) / 2;
    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - winH) / 2;

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST,
        kSettingsClassName,
        L"JustSnip - 快捷键与设置",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        x, y, winW, winH,
        ownerWindow,
        nullptr,
        hInstance,
        st);

    if (hwnd) {
        g_activeSettingsHwnd = hwnd;
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        SetFocus(st->hotkeyEdit);
    } else {
        delete st;
    }
}

} // namespace justsnip

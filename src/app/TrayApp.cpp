#include "app/TrayApp.h"
#include "app/SettingsDialog.h"
#include "resource.h"

#include <cstdio>
#include <cwchar>

namespace justsnip {

namespace {

constexpr UINT kMsgTrayIcon = WM_APP + 1;
constexpr int kHotkeyIdCapture = 1;
constexpr UINT_PTR kTimerStartScroll = 3001;

} // namespace

int TrayApp::Run(HINSTANCE hInstance) {
    hInstance_ = hInstance;
    config_ = ConfigStore::Load();
    msgTaskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = hInstance_;
    wc.hIcon = LoadIconW(hInstance_, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.lpszClassName = kTrayWindowClass;
    if (!RegisterClassExW(&wc)) {
        return 1;
    }

    hwnd_ = CreateWindowExW(
        0,
        kTrayWindowClass,
        L"JustSnip",
        WS_OVERLAPPEDWINDOW,
        0, 0, 0, 0,
        nullptr,
        nullptr,
        hInstance_,
        this);
    if (!hwnd_) {
        return 1;
    }

    AddTrayIcon();

    if (!RegisterCaptureHotkey(config_.hotkeyModifiers, config_.hotkeyVk)) {
        const std::wstring hk = ConfigStore::FormatHotkey(config_.hotkeyModifiers, config_.hotkeyVk);
        ShowBalloon(
            L"JustSnip 快捷键冲突",
            L"默认快捷键 " + hk + L" 已被其它程序占用，请右键托盘图标修改快捷键。");
    }

    // Trim working set immediately after startup so idle RAM stays minimal (< 8 MB)
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hotkeyRegistered_) {
        UnregisterHotKey(hwnd_, kHotkeyIdCapture);
    }
    RemoveTrayIcon();
    return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK TrayApp::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TrayApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<TrayApp*>(cs->lpCreateParams);
        if (self) {
            self->hwnd_ = hwnd;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TrayApp::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msgTaskbarCreated_ != 0 && msg == msgTaskbarCreated_) {
        trayAdded_ = false;
        AddTrayIcon();
        return 0;
    }

    switch (msg) {
        case WM_HOTKEY:
            if (wParam == kHotkeyIdCapture) {
                TriggerCapture();
                return 0;
            }
            break;

        case kMsgTriggerCapture:
            TriggerCapture();
            return 0;

        case WM_TIMER:
            if (wParam == kTimerStartScroll) {
                KillTimer(hwnd, kTimerStartScroll);
                StartPendingScrollCapture();
                return 0;
            }
            break;

        case kMsgTrayIcon:
            if (lParam == WM_LBUTTONUP) {
                TriggerCapture();
                return 0;
            }
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                ShowContextMenu();
                return 0;
            }
            break;

        case WM_COMMAND: {
            switch (LOWORD(wParam)) {
                case IDM_TRAY_CAPTURE:
                    TriggerCapture();
                    return 0;
                case IDM_TRAY_SETTINGS:
                    OpenSettings();
                    return 0;
                case IDM_TRAY_AUTOSTART:
                    config_.autoStart = !config_.autoStart;
                    ConfigStore::Save(config_);
                    return 0;
                case IDM_TRAY_EXIT:
                    if (scrollSession_) {
                        scrollSession_->CancelAndClose();
                        scrollSession_.reset();
                    }
                    if (overlay_) {
                        overlay_->CancelAndClose();
                        overlay_.reset();
                    }
                    PostQuitMessage(0);
                    return 0;
            }
            break;
        }

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool TrayApp::AddTrayIcon() {
    nid_ = {};
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = kMsgTrayIcon;
    nid_.hIcon = static_cast<HICON>(LoadImageW(
        hInstance_,
        MAKEINTRESOURCEW(IDI_APP_ICON),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR));

    const std::wstring tip = L"JustSnip 截图 (" +
        ConfigStore::FormatHotkey(config_.hotkeyModifiers, config_.hotkeyVk) + L")";
    wcsncpy_s(nid_.szTip, tip.c_str(), _TRUNCATE);

    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE;
    return trayAdded_;
}

void TrayApp::UpdateTrayTooltip() {
    if (!trayAdded_) return;
    nid_.uFlags = NIF_TIP;
    const std::wstring tip = L"JustSnip 截图 (" +
        ConfigStore::FormatHotkey(config_.hotkeyModifiers, config_.hotkeyVk) + L")";
    wcsncpy_s(nid_.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

void TrayApp::RemoveTrayIcon() {
    if (trayAdded_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        trayAdded_ = false;
    }
    if (nid_.hIcon) {
        DestroyIcon(nid_.hIcon);
        nid_.hIcon = nullptr;
    }
}

void TrayApp::ShowBalloon(const std::wstring& title, const std::wstring& text) {
    if (!trayAdded_) return;
    NOTIFYICONDATAW b = nid_;
    b.uFlags = NIF_INFO;
    b.dwInfoFlags = NIIF_INFO;
    wcsncpy_s(b.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(b.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &b);
}

void TrayApp::ShowContextMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    const std::wstring capLabel = L"开始截图 (" +
        ConfigStore::FormatHotkey(config_.hotkeyModifiers, config_.hotkeyVk) + L")";
    AppendMenuW(menu, MF_STRING, IDM_TRAY_CAPTURE, capLabel.c_str());
    AppendMenuW(menu, MF_STRING, IDM_TRAY_SETTINGS, L"快捷键设置...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(
        menu,
        MF_STRING | (config_.autoStart ? MF_CHECKED : MF_UNCHECKED),
        IDM_TRAY_AUTOSTART,
        L"开机自动启动");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"退出 JustSnip");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

bool TrayApp::RegisterCaptureHotkey(UINT modifiers, UINT vk) {
    if (hotkeyRegistered_) {
        UnregisterHotKey(hwnd_, kHotkeyIdCapture);
        hotkeyRegistered_ = false;
    }
    const BOOL ok = RegisterHotKey(hwnd_, kHotkeyIdCapture, modifiers | MOD_NOREPEAT, vk);
    hotkeyRegistered_ = (ok != FALSE);
    return hotkeyRegistered_;
}

void TrayApp::TriggerCapture() {
    if (scrollSession_ && scrollSession_->IsActive()) {
        scrollSession_->CancelAndClose();
        scrollSession_.reset();
    }
    if (overlay_ && overlay_->IsActive()) {
        return;
    }
    overlay_ = std::make_unique<CaptureOverlay>();
    const bool started = overlay_->StartCapture(
        hInstance_,
        hwnd_,
        [this]() {},
        [this](const RECT& screenRect) {
            ScheduleScrollCapture(screenRect);
        });
    if (!started) {
        overlay_.reset();
    }
}

void TrayApp::ScheduleScrollCapture(const RECT& screenRect) {
    pendingScrollRect_ = screenRect;
    hasPendingScrollRect_ = true;
    // Brief 60ms delay ensures DWM fully clears CaptureOverlay before Frame 0 is captured
    SetTimer(hwnd_, kTimerStartScroll, 60, nullptr);
}

void TrayApp::StartPendingScrollCapture() {
    if (!hasPendingScrollRect_) return;
    hasPendingScrollRect_ = false;

    scrollSession_ = std::make_unique<ScrollCaptureSession>();
    const bool started = scrollSession_->Start(hInstance_, hwnd_, pendingScrollRect_, [this]() {});
    if (!started) {
        scrollSession_.reset();
    }
}

void TrayApp::OpenSettings() {
    SettingsDialog::Show(hInstance_, hwnd_, config_, [this](const AppConfig& newCfg) -> bool {
        const AppConfig prev = config_;
        if (!RegisterCaptureHotkey(newCfg.hotkeyModifiers, newCfg.hotkeyVk)) {
            // Restore previous hotkey if new one conflicts
            RegisterCaptureHotkey(prev.hotkeyModifiers, prev.hotkeyVk);
            return false;
        }
        config_ = newCfg;
        ConfigStore::Save(config_);
        UpdateTrayTooltip();
        return true;
    });
}

} // namespace justsnip

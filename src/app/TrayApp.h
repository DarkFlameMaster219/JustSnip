#pragma once

#include "app/Config.h"
#include "overlay/CaptureOverlay.h"

#include <windows.h>
#include <shellapi.h>
#include <memory>

namespace justsnip {

class TrayApp {
public:
    static constexpr wchar_t kTrayWindowClass[] = L"JustSnip_TrayHost_WndClass";
    static constexpr UINT kMsgTriggerCapture = WM_APP + 10;

    int Run(HINSTANCE hInstance);

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool AddTrayIcon();
    void UpdateTrayTooltip();
    void RemoveTrayIcon();
    void ShowBalloon(const std::wstring& title, const std::wstring& text);
    void ShowContextMenu();

    bool RegisterCaptureHotkey(UINT modifiers, UINT vk);
    void TriggerCapture();
    void OpenSettings();

    HINSTANCE hInstance_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT msgTaskbarCreated_ = 0;
    NOTIFYICONDATAW nid_{};
    bool trayAdded_ = false;
    bool hotkeyRegistered_ = false;

    AppConfig config_{};
    std::unique_ptr<CaptureOverlay> overlay_;
};

} // namespace justsnip

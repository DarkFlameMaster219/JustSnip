#include "app/TrayApp.h"

#include <commctrl.h>
#include <objbase.h>
#include <windows.h>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR /*lpCmdLine*/, int /*nCmdShow*/) {
    // Enable Per-Monitor DPI Awareness V2 before any window or screen metrics call
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Single-instance check: re-launching JustSnip.exe triggers an immediate capture in the running instance
    HANDLE hMutex = CreateMutexW(nullptr, FALSE, L"Local\\JustSnip_SingleInstance_Mutex_v1");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(justsnip::TrayApp::kTrayWindowClass, nullptr)) {
            PostMessageW(existing, justsnip::TrayApp::kMsgTriggerCapture, 0, 0);
        }
        CloseHandle(hMutex);
        return 0;
    }

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    justsnip::TrayApp app;
    const int exitCode = app.Run(hInstance);

    if (SUCCEEDED(hrCom)) {
        CoUninitialize();
    }
    if (hMutex) {
        CloseHandle(hMutex);
    }
    return exitCode;
}

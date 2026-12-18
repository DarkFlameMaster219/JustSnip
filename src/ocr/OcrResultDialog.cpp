#include "ocr/OcrResultDialog.h"
#include "resource.h"

#include <algorithm>
#include <cstring>

namespace justsnip {

namespace {

constexpr wchar_t kOcrClassName[] = L"JustSnip_OcrResult_WndClass";

struct OcrWindowState {
    HWND editHwnd = nullptr;
    HWND btnCopyHwnd = nullptr;
    HWND btnCloseHwnd = nullptr;
    HWND statusHwnd = nullptr;
    HFONT uiFont = nullptr;
    HFONT editFont = nullptr;
    std::wstring text;
};

void CopyUnicodeTextToClipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* dst = GlobalLock(hMem);
        if (dst) {
            std::memcpy(dst, text.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

void LayoutOcrControls(HWND hwnd, OcrWindowState* st) {
    if (!st) return;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const UINT dpi = GetDpiForWindow(hwnd);
    auto S = [dpi](int px) { return MulDiv(px, static_cast<int>(dpi), 96); };

    const int pad = S(12);
    const int footerH = S(34);
    const int btnW = S(104);
    const int closeW = S(76);
    const int btnH = S(30);

    const int editH = std::max(S(80), h - pad * 3 - footerH);
    MoveWindow(st->editHwnd, pad, pad, std::max(S(100), w - pad * 2), editH, TRUE);

    const int fy = h - pad - btnH;
    MoveWindow(st->btnCloseHwnd, w - pad - closeW, fy, closeW, btnH, TRUE);
    MoveWindow(st->btnCopyHwnd, w - pad - closeW - S(8) - btnW, fy, btnW, btnH, TRUE);
    MoveWindow(st->statusHwnd, pad, fy + S(6), std::max(S(60), w - pad * 2 - closeW - btnW - S(16)), S(20), TRUE);
}

LRESULT CALLBACK OcrWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<OcrWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = reinterpret_cast<OcrWindowState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            return TRUE;
        }

        case WM_CREATE: {
            if (!st) return -1;
            const UINT dpi = GetDpiForWindow(hwnd);
            auto S = [dpi](int px) { return MulDiv(px, static_cast<int>(dpi), 96); };

            st->uiFont = CreateFontW(
                -S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
            st->editFont = CreateFontW(
                -S(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

            st->editHwnd = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", st->text.c_str(),
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
                0, 0, 100, 100, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_OCR_EDIT)),
                nullptr, nullptr);
            SendMessageW(st->editHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->editFont), TRUE);

            st->statusHwnd = CreateWindowExW(
                0, L"STATIC", L"Windows 本地离线 OCR 识别完成",
                WS_CHILD | WS_VISIBLE,
                0, 0, 100, 20, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_OCR_STATUS)),
                nullptr, nullptr);
            SendMessageW(st->statusHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);

            st->btnCopyHwnd = CreateWindowExW(
                0, L"BUTTON", L"复制全部文字",
                WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                0, 0, 100, 30, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_OCR_COPY)),
                nullptr, nullptr);
            SendMessageW(st->btnCopyHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);

            st->btnCloseHwnd = CreateWindowExW(
                0, L"BUTTON", L"关闭",
                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                0, 0, 76, 30, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_OCR_CLOSE)),
                nullptr, nullptr);
            SendMessageW(st->btnCloseHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);

            LayoutOcrControls(hwnd, st);
            return 0;
        }

        case WM_SIZE:
            LayoutOcrControls(hwnd, st);
            return 0;

        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            if (id == IDC_OCR_COPY && st) {
                const int len = GetWindowTextLengthW(st->editHwnd);
                std::wstring current(static_cast<size_t>(len) + 1, L'\0');
                GetWindowTextW(st->editHwnd, current.data(), len + 1);
                current.resize(static_cast<size_t>(len));
                CopyUnicodeTextToClipboard(hwnd, current);
                SetWindowTextW(st->statusHwnd, L"已复制到剪贴板！");
                return 0;
            }
            if (id == IDC_OCR_CLOSE) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_NCDESTROY:
            if (st) {
                if (st->uiFont) DeleteObject(st->uiFont);
                if (st->editFont) DeleteObject(st->editFont);
                delete st;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            }
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void OcrResultDialog::Show(HINSTANCE hInstance, HWND ownerWindow, const std::wstring& text) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = OcrWindowProc;
        wc.hInstance = hInstance;
        wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = kOcrClassName;
        RegisterClassExW(&wc);
        registered = true;
    }

    auto* st = new OcrWindowState{};
    st->text = text;

    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR hMon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    const int winW = 540;
    const int winH = 380;
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - winW) / 2;
    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - winH) / 2;

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST,
        kOcrClassName,
        L"JustSnip - 文字提取结果 (OCR)",
        WS_OVERLAPPEDWINDOW,
        x, y, winW, winH,
        ownerWindow,
        nullptr,
        hInstance,
        st);

    if (hwnd) {
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        SetFocus(st->editHwnd);
    } else {
        delete st;
    }
}

} // namespace justsnip

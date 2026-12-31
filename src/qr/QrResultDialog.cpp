#include "qr/QrResultDialog.h"
#include "resource.h"

#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <cstring>

namespace justsnip {

namespace {

constexpr wchar_t kQrClassName[] = L"JustSnip_QrResult_WndClass";

struct QrWindowState {
    HWND comboHwnd = nullptr;
    HWND editHwnd = nullptr;
    HWND btnOpenHwnd = nullptr;
    HWND btnCopyHwnd = nullptr;
    HWND btnCloseHwnd = nullptr;
    HWND statusHwnd = nullptr;
    HFONT uiFont = nullptr;
    HFONT editFont = nullptr;
    std::vector<QrCodeItem> items;
    size_t selectedIndex = 0;
};

std::wstring TrimWhitespace(const std::wstring& s) {
    const size_t first = s.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) {
        return L"";
    }
    const size_t last = s.find_last_not_of(L" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::wstring MakeComboLabel(size_t index, const std::wstring& text) {
    std::wstring oneLine;
    oneLine.reserve(std::min<size_t>(48, text.size()));
    for (wchar_t ch : text) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t') {
            if (oneLine.empty() || oneLine.back() != L' ') {
                oneLine.push_back(L' ');
            }
        } else {
            oneLine.push_back(ch);
        }
        if (oneLine.size() >= 36) {
            break;
        }
    }
    if (text.size() > 36) {
        oneLine += L"...";
    }
    return L"二维码 " + std::to_wstring(index + 1) + L": " + oneLine;
}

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

void LayoutQrControls(HWND hwnd, QrWindowState* st) {
    if (!st) return;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const UINT dpi = GetDpiForWindow(hwnd);
    auto S = [dpi](int px) { return MulDiv(px, static_cast<int>(dpi), 96); };

    const int pad = S(12);
    const int footerH = S(34);
    const int gap = S(8);
    const int btnH = S(30);
    const int openW = S(88);
    const int copyW = S(88);
    const int closeW = S(68);

    int topY = pad;
    if (st->comboHwnd && st->items.size() > 1) {
        ShowWindow(st->comboHwnd, SW_SHOW);
        const int comboH = S(26);
        MoveWindow(st->comboHwnd, pad, topY, std::max(S(100), w - pad * 2), S(200), TRUE);
        topY += comboH + gap;
    } else if (st->comboHwnd) {
        ShowWindow(st->comboHwnd, SW_HIDE);
    }

    const int editH = std::max(S(72), h - topY - pad * 2 - footerH);
    MoveWindow(st->editHwnd, pad, topY, std::max(S(100), w - pad * 2), editH, TRUE);

    const int fy = h - pad - btnH;
    int rightX = w - pad;

    rightX -= closeW;
    MoveWindow(st->btnCloseHwnd, rightX, fy, closeW, btnH, TRUE);

    rightX -= (gap + copyW);
    MoveWindow(st->btnCopyHwnd, rightX, fy, copyW, btnH, TRUE);

    const bool showOpen = (st->selectedIndex < st->items.size()) && st->items[st->selectedIndex].isUrl;
    if (showOpen) {
        rightX -= (gap + openW);
        MoveWindow(st->btnOpenHwnd, rightX, fy, openW, btnH, TRUE);
        ShowWindow(st->btnOpenHwnd, SW_SHOW);
    } else {
        ShowWindow(st->btnOpenHwnd, SW_HIDE);
    }

    const int statusW = std::max(S(40), rightX - pad - gap);
    MoveWindow(st->statusHwnd, pad, fy + S(6), statusW, S(20), TRUE);
}

void ApplySelectedItem(HWND hwnd, QrWindowState* st, size_t idx) {
    if (!st || idx >= st->items.size()) return;
    st->selectedIndex = idx;
    SetWindowTextW(st->editHwnd, st->items[idx].text.c_str());
    LayoutQrControls(hwnd, st);
}

LRESULT CALLBACK QrEditSubclassProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData) {
    if (msg == WM_KEYDOWN && wParam == VK_ESCAPE) {
        HWND parent = reinterpret_cast<HWND>(dwRefData);
        if (parent) {
            DestroyWindow(parent);
            return 0;
        }
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK QrWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<QrWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = reinterpret_cast<QrWindowState*>(cs->lpCreateParams);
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

            st->comboHwnd = CreateWindowExW(
                0, L"COMBOBOX", L"",
                WS_CHILD | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                0, 0, 100, 120, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_QR_COMBO)),
                nullptr, nullptr);
            SendMessageW(st->comboHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);
            for (size_t i = 0; i < st->items.size(); ++i) {
                const std::wstring label = MakeComboLabel(i, st->items[i].text);
                SendMessageW(st->comboHwnd, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            }
            if (!st->items.empty()) {
                SendMessageW(st->comboHwnd, CB_SETCURSEL, 0, 0);
            }

            st->editHwnd = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
                0, 0, 100, 100, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_QR_EDIT)),
                nullptr, nullptr);
            SendMessageW(st->editHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->editFont), TRUE);
            SetWindowSubclass(st->editHwnd, QrEditSubclassProc, 1, reinterpret_cast<DWORD_PTR>(hwnd));

            const std::wstring statusInit = st->items.size() > 1
                ? (L"共识别到 " + std::to_wstring(st->items.size()) + L" 个二维码")
                : L"离线二维码识别完成";
            st->statusHwnd = CreateWindowExW(
                0, L"STATIC", statusInit.c_str(),
                WS_CHILD | WS_VISIBLE,
                0, 0, 100, 20, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_QR_STATUS)),
                nullptr, nullptr);
            SendMessageW(st->statusHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);

            st->btnOpenHwnd = CreateWindowExW(
                0, L"BUTTON", L"打开链接",
                WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                0, 0, 88, 30, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_QR_OPEN_URL)),
                nullptr, nullptr);
            SendMessageW(st->btnOpenHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);

            st->btnCopyHwnd = CreateWindowExW(
                0, L"BUTTON", L"复制内容",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                0, 0, 88, 30, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_QR_COPY)),
                nullptr, nullptr);
            SendMessageW(st->btnCopyHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);

            st->btnCloseHwnd = CreateWindowExW(
                0, L"BUTTON", L"关闭",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                0, 0, 68, 30, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_QR_CLOSE)),
                nullptr, nullptr);
            SendMessageW(st->btnCloseHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->uiFont), TRUE);

            if (!st->items.empty()) {
                ApplySelectedItem(hwnd, st, 0);
            } else {
                LayoutQrControls(hwnd, st);
            }
            return 0;
        }

        case WM_SIZE:
            LayoutQrControls(hwnd, st);
            return 0;

        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (id == IDC_QR_COMBO && code == CBN_SELCHANGE && st) {
                const LRESULT sel = SendMessageW(st->comboHwnd, CB_GETCURSEL, 0, 0);
                if (sel >= 0) {
                    ApplySelectedItem(hwnd, st, static_cast<size_t>(sel));
                }
                return 0;
            }
            if (id == IDC_QR_COPY && st) {
                const int len = GetWindowTextLengthW(st->editHwnd);
                std::wstring current(static_cast<size_t>(len) + 1, L'\0');
                GetWindowTextW(st->editHwnd, current.data(), len + 1);
                current.resize(static_cast<size_t>(len));
                CopyUnicodeTextToClipboard(hwnd, current);
                SetWindowTextW(st->statusHwnd, L"已复制到剪贴板！");
                return 0;
            }
            if (id == IDC_QR_OPEN_URL && st) {
                const int len = GetWindowTextLengthW(st->editHwnd);
                std::wstring current(static_cast<size_t>(len) + 1, L'\0');
                GetWindowTextW(st->editHwnd, current.data(), len + 1);
                current.resize(static_cast<size_t>(len));
                const std::wstring url = TrimWhitespace(current);
                if (QrDecoder::IsWebUrl(url)) {
                    ShellExecuteW(hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    SetWindowTextW(st->statusHwnd, L"已在浏览器中打开链接");
                } else {
                    SetWindowTextW(st->statusHwnd, L"仅支持打开 http/https 链接");
                }
                return 0;
            }
            if (id == IDC_QR_CLOSE) {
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
                if (st->editHwnd) {
                    RemoveWindowSubclass(st->editHwnd, QrEditSubclassProc, 1);
                }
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

void QrResultDialog::Show(HINSTANCE hInstance, HWND ownerWindow, const std::vector<QrCodeItem>& items) {
    if (items.empty()) {
        return;
    }

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = QrWindowProc;
        wc.hInstance = hInstance;
        wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = kQrClassName;
        RegisterClassExW(&wc);
        registered = true;
    }

    auto* st = new QrWindowState{};
    st->items = items;

    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR hMon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    const UINT dpi = GetDpiForSystem();
    auto S = [dpi](int px) { return MulDiv(px, static_cast<int>(dpi), 96); };
    const int winW = S(540);
    const int winH = S(340);
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - winW) / 2;
    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - winH) / 2;

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST,
        kQrClassName,
        L"JustSnip - 二维码识别结果",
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

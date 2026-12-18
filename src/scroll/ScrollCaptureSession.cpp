#include "scroll/ScrollCaptureSession.h"
#include "annotation/AnnotationTypes.h"
#include "export/ImageExporter.h"

#include <shellscalingapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace justsnip {

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kScrollFrameClass[] = L"JustSnip_ScrollFrame_WndClass";
constexpr wchar_t kScrollPanelClass[] = L"JustSnip_ScrollPanel_WndClass";
constexpr UINT_PTR kScrollTimerId = 2001;
constexpr UINT WM_SCROLL_KEY_CANCEL = WM_APP + 61;
constexpr UINT WM_SCROLL_KEY_FINISH = WM_APP + 62;

ScrollCaptureSession* g_activeScrollSession = nullptr;

// Windows 10 2004+ constant to exclude our own UI from BitBlt captures while keeping it visible to the user
#ifndef WDA_EXCLUDEFROMCAPTURE
constexpr DWORD WDA_EXCLUDEFROMCAPTURE = 0x00000011;
#endif

bool PtInRectF(const D2D1_RECT_F& r, D2D1_POINT_2F p) {
    return p.x >= r.left && p.x <= r.right && p.y >= r.top && p.y <= r.bottom;
}

} // namespace

ScrollCaptureSession::ScrollCaptureSession() = default;

ScrollCaptureSession::~ScrollCaptureSession() {
    CancelAndClose();
}

bool ScrollCaptureSession::Start(
    HINSTANCE hInstance,
    HWND ownerWindow,
    const RECT& captureScreenRect,
    OnClosedCallback onClosed) {
    if (panelHwnd_) {
        return false;
    }

    const int w = captureScreenRect.right - captureScreenRect.left;
    const int h = captureScreenRect.bottom - captureScreenRect.top;
    if (w < 32 || h < 48) {
        return false;
    }

    hInstance_ = hInstance;
    ownerWindow_ = ownerWindow;
    captureRect_ = captureScreenRect;
    onClosed_ = std::move(onClosed);
    closing_ = false;
    autoScroll_ = false;
    cursorPlacedOnce_ = false;
    waitingForSettle_ = false;
    noChangeStreak_ = 0;
    warningState_ = false;
    statusText_ = L"请滚动鼠标滚轮进行拼接";

    // Adaptive wheel step based on capture height so short panes never overshoot overlap
    if (h < 280) {
        wheelNotches_ = 1;
    } else if (h < 520) {
        wheelNotches_ = 2;
    } else {
        wheelNotches_ = 3;
    }

    // Query DPI scale on the monitor containing the capture rect
    POINT centerPt{(captureRect_.left + captureRect_.right) / 2, (captureRect_.top + captureRect_.bottom) / 2};
    HMONITOR hMon = MonitorFromPoint(centerPt, MONITOR_DEFAULTTONEAREST);
    UINT dpiX = 96, dpiY = 96;
    if (hMon && SUCCEEDED(GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY))) {
        uiScale_ = std::clamp(static_cast<float>(dpiX) / 96.0f, 1.0f, 2.5f);
    } else {
        uiScale_ = 1.0f;
    }
    panelW_ = static_cast<int>(std::round(256.0f * uiScale_));
    panelH_ = static_cast<int>(std::round(470.0f * uiScale_));

    // Capture initial frame BEFORE showing overlays
    if (!CaptureRegionBgra(captureScratch_)) {
        return false;
    }
    if (!stitcher_.Begin(w, h, captureScratch_)) {
        return false;
    }

    if (!CreateFrameWindow() || !CreatePanelWindow()) {
        CancelAndClose();
        return false;
    }

    if (!CreatePanelD2DResources()) {
        CancelAndClose();
        return false;
    }

    LayoutPanelRects();
    UpdatePreviewBitmap();
    ShowWindow(frameHwnd_, SW_SHOWNOACTIVATE);
    ShowWindow(panelHwnd_, SW_SHOWNOACTIVATE);
    RenderPanel();

    // Install lightweight session-scoped keyboard hook so Esc (cancel) & Enter (finish & copy)
    // work reliably even when Chrome/WeChat/other windows hold keyboard focus.
    g_activeScrollSession = this;
    inModalDialog_ = false;
    kbHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, hInstance_, 0);

    // Default manual mode: fast responsive polling without hijacking cursor
    SetTimer(panelHwnd_, kScrollTimerId, 140, nullptr);
    return true;
}

LRESULT CALLBACK ScrollCaptureSession::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_activeScrollSession && !g_activeScrollSession->inModalDialog_ &&
        !g_activeScrollSession->closing_ && g_activeScrollSession->panelHwnd_) {
        if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
            const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
            if (kb->vkCode == VK_ESCAPE) {
                PostMessageW(g_activeScrollSession->panelHwnd_, WM_SCROLL_KEY_CANCEL, 0, 0);
                return 1;
            }
            if (kb->vkCode == VK_RETURN) {
                const bool modHeld =
                    (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 ||
                    (GetAsyncKeyState(VK_MENU) & 0x8000) != 0 ||
                    (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                if (!modHeld) {
                    PostMessageW(g_activeScrollSession->panelHwnd_, WM_SCROLL_KEY_FINISH, 0, 0);
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void ScrollCaptureSession::CancelAndClose() {
    if (closing_) return;
    closing_ = true;

    if (kbHook_) {
        UnhookWindowsHookEx(kbHook_);
        kbHook_ = nullptr;
    }
    if (g_activeScrollSession == this) {
        g_activeScrollSession = nullptr;
    }

    if (panelHwnd_) {
        KillTimer(panelHwnd_, kScrollTimerId);
        HWND ph = panelHwnd_;
        panelHwnd_ = nullptr;
        ReleasePanelD2DResources();
        DestroyWindow(ph);
    } else {
        ReleasePanelD2DResources();
    }

    if (frameHwnd_) {
        HWND fh = frameHwnd_;
        frameHwnd_ = nullptr;
        DestroyWindow(fh);
    }

    stitcher_.Clear();
    captureScratch_.clear();
    captureScratch_.shrink_to_fit();

    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    auto cb = std::move(onClosed_);
    onClosed_ = nullptr;
    closing_ = false;
    if (cb) {
        cb();
    }
}

LRESULT CALLBACK ScrollCaptureSession::FrameWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool ScrollCaptureSession::CreateFrameWindow() {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = FrameWindowProc;
        wc.hInstance = hInstance_;
        wc.lpszClassName = kScrollFrameClass;
        RegisterClassExW(&wc);
        registered = true;
    }

    const int pad = std::max(3, static_cast<int>(std::round(4.0f * uiScale_)));
    const int fx = captureRect_.left - pad;
    const int fy = captureRect_.top - pad;
    const int fw = (captureRect_.right - captureRect_.left) + pad * 2;
    const int fh = (captureRect_.bottom - captureRect_.top) + pad * 2;

    frameHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
        kScrollFrameClass,
        L"JustSnip Scroll Frame",
        WS_POPUP,
        fx, fy, fw, fh,
        nullptr,
        nullptr,
        hInstance_,
        nullptr);

    if (!frameHwnd_) {
        return false;
    }

    // Belt-and-suspenders: exclude frame from screen captures even if DWM clips near edges
    SetWindowDisplayAffinity(frameHwnd_, WDA_EXCLUDEFROMCAPTURE);
    UpdateFrameBorderVisual();
    return true;
}

void ScrollCaptureSession::UpdateFrameBorderVisual() {
    if (!frameHwnd_) return;
    RECT wr{};
    GetWindowRect(frameHwnd_, &wr);
    const int w = wr.right - wr.left;
    const int h = wr.bottom - wr.top;
    if (w <= 0 || h <= 0) return;

    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && bits) {
        std::memset(bits, 0, static_cast<size_t>(w) * h * 4);
        const int thickness = std::max(2, static_cast<int>(std::round(3.0f * uiScale_)));
        // Premultiplied BGRA WeChat green (#07C160 -> B=0x60, G=0xC1, R=0x07, A=0xFF)
        const uint32_t borderColor = 0xFF07C160u;
        uint32_t* px = static_cast<uint32_t*>(bits);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (x < thickness || x >= w - thickness || y < thickness || y >= h - thickness) {
                    px[static_cast<size_t>(y) * w + x] = borderColor;
                }
            }
        }

        HGDIOBJ oldObj = SelectObject(memDc, bmp);
        POINT ptDst{wr.left, wr.top};
        SIZE sz{w, h};
        POINT ptSrc{0, 0};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;
        UpdateLayeredWindow(frameHwnd_, screenDc, &ptDst, &sz, memDc, &ptSrc, 0, &bf, ULW_ALPHA);
        SelectObject(memDc, oldObj);
        DeleteObject(bmp);
    }
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
}

bool ScrollCaptureSession::CreatePanelWindow() {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = PanelWindowProc;
        wc.hInstance = hInstance_;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kScrollPanelClass;
        RegisterClassExW(&wc);
        registered = true;
    }

    POINT centerPt{(captureRect_.left + captureRect_.right) / 2, (captureRect_.top + captureRect_.bottom) / 2};
    HMONITOR hMon = MonitorFromPoint(centerPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    const int gap = static_cast<int>(std::round(14.0f * uiScale_));
    int px = captureRect_.right + gap;
    if (px + panelW_ > mi.rcWork.right - 8) {
        px = captureRect_.left - gap - panelW_;
    }
    if (px < mi.rcWork.left + 8) {
        // Full-width selection: dock cleanly near right edge (excluded from BitBlt via WDA_EXCLUDEFROMCAPTURE!)
        px = mi.rcWork.right - panelW_ - 16;
    }
    int py = std::clamp<int>(
        captureRect_.top,
        mi.rcWork.top + 8,
        std::max<int>(mi.rcWork.top + 8, mi.rcWork.bottom - panelH_ - 8));

    panelHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kScrollPanelClass,
        L"JustSnip 长截图",
        WS_POPUP,
        px, py, panelW_, panelH_,
        nullptr,
        nullptr,
        hInstance_,
        this);

    if (!panelHwnd_) {
        return false;
    }

    // Critical: Exclude floating control panel from BitBlt captures even if user drags it over capture area!
    SetWindowDisplayAffinity(panelHwnd_, WDA_EXCLUDEFROMCAPTURE);
    return true;
}

bool ScrollCaptureSession::CreatePanelD2DResources() {
    if (!d2dFactory_) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf()))) {
            return false;
        }
    }
    if (!dwriteFactory_) {
        if (FAILED(DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED,
                __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
            return false;
        }
    }

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(
        panelHwnd_,
        D2D1::SizeU(static_cast<UINT32>(panelW_), static_cast<UINT32>(panelH_)),
        D2D1_PRESENT_OPTIONS_IMMEDIATELY);

    if (FAILED(d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &renderTarget_))) {
        return false;
    }
    renderTarget_->SetDpi(96.0f, 96.0f);
    return true;
}

void ScrollCaptureSession::ReleasePanelD2DResources() {
    previewBitmap_.Reset();
    renderTarget_.Reset();
}

void ScrollCaptureSession::LayoutPanelRects() {
    const float s = uiScale_;
    const float w = static_cast<float>(panelW_);
    const float h = static_cast<float>(panelH_);
    const float pad = 12.0f * s;

    headerRect_ = D2D1::RectF(0.0f, 0.0f, w, 46.0f * s);

    const float btnH = 34.0f * s;
    const float btnGap = 8.0f * s;
    const float btnW = (w - pad * 2.0f - btnGap) * 0.5f;
    const float row2Y = h - pad - btnH;
    const float row1Y = row2Y - btnGap - btnH;

    btnAutoRect_ = D2D1::RectF(pad, row1Y, pad + btnW, row1Y + btnH);
    btnSaveRect_ = D2D1::RectF(pad + btnW + btnGap, row1Y, w - pad, row1Y + btnH);
    btnCancelRect_ = D2D1::RectF(pad, row2Y, pad + btnW, row2Y + btnH);
    btnDoneRect_ = D2D1::RectF(pad + btnW + btnGap, row2Y, w - pad, row2Y + btnH);

    const float infoH = 36.0f * s;
    previewRect_ = D2D1::RectF(pad, headerRect_.bottom + 6.0f * s, w - pad, row1Y - infoH - 6.0f * s);
}

void ScrollCaptureSession::UpdatePreviewBitmap() {
    if (!renderTarget_ || !stitcher_.IsInitialized()) return;

    // Show the latest tail of the stitched image proportional to the preview viewport aspect ratio
    const float boxW = std::max(40.0f, previewRect_.right - previewRect_.left);
    const float boxH = std::max(40.0f, previewRect_.bottom - previewRect_.top);
    const int tailRows = std::max(
        stitcher_.FrameHeight(),
        static_cast<int>(std::round(static_cast<float>(stitcher_.Width()) * (boxH / boxW))));

    RenderedSelection tail{};
    if (!stitcher_.BuildTailPreviewBgra(tailRows, tail) || !tail.IsValid()) {
        return;
    }

    previewBitmap_.Reset();
    D2D1_BITMAP_PROPERTIES bmpProps = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        96.0f,
        96.0f);
    if (SUCCEEDED(renderTarget_->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(tail.width), static_cast<UINT32>(tail.height)),
            tail.pixels.data(),
            static_cast<UINT32>(tail.stride),
            bmpProps,
            &previewBitmap_))) {
        previewBmpW_ = tail.width;
        previewBmpH_ = tail.height;
    }
}

bool ScrollCaptureSession::CaptureRegionBgra(std::vector<uint8_t>& outBgra) const {
    const int w = captureRect_.right - captureRect_.left;
    const int h = captureRect_.bottom - captureRect_.top;
    if (w <= 0 || h <= 0) return false;

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;
    HDC memDc = CreateCompatibleDC(screenDc);
    if (!memDc) {
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) {
        DeleteDC(memDc);
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    HGDIOBJ oldObj = SelectObject(memDc, dib);
    const BOOL ok = BitBlt(memDc, 0, 0, w, h, screenDc, captureRect_.left, captureRect_.top, SRCCOPY);
    if (ok) {
        const size_t totalBytes = static_cast<size_t>(w) * 4 * h;
        outBgra.resize(totalBytes);
        std::memcpy(outBgra.data(), bits, totalBytes);
        uint32_t* px = reinterpret_cast<uint32_t*>(outBgra.data());
        const size_t count = static_cast<size_t>(w) * h;
        for (size_t i = 0; i < count; ++i) {
            px[i] |= 0xFF000000u;
        }
    }

    SelectObject(memDc, oldObj);
    DeleteObject(dib);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    return ok != FALSE;
}

void ScrollCaptureSession::PlaceCursorInsideCapture() {
    POINT cur{};
    GetCursorPos(&cur);
    if (PtInRect(&captureRect_, cur)) {
        return;
    }
    const int tx = captureRect_.left + (captureRect_.right - captureRect_.left) / 2;
    const int ty = captureRect_.top + (captureRect_.bottom - captureRect_.top) / 2;
    SetCursorPos(tx, ty);
}

void ScrollCaptureSession::SendAutoScrollWheel() {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(-WHEEL_DELTA * wheelNotches_);
    SendInput(1, &input, sizeof(INPUT));
}

void ScrollCaptureSession::OnCaptureTick() {
    if (closing_ || !panelHwnd_) return;

    POINT cur{};
    GetCursorPos(&cur);
    RECT panelWr{};
    GetWindowRect(panelHwnd_, &panelWr);
    bool cursorOnPanel = PtInRect(&panelWr, cur) != FALSE;
    bool cursorInCapture = PtInRect(&captureRect_, cur) != FALSE;

    if (autoScroll_) {
        if (!cursorPlacedOnce_) {
            // Wait until user releases left click from toolbar button before moving cursor into capture pane
            if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) {
                return;
            }
            PlaceCursorInsideCapture();
            cursorPlacedOnce_ = true;
            GetCursorPos(&cur);
            cursorOnPanel = PtInRect(&panelWr, cur) != FALSE;
            cursorInCapture = PtInRect(&captureRect_, cur) != FALSE;
        }

        if (!waitingForSettle_) {
            // Do not fight the user when hovering control panel or outside capture area
            if (cursorOnPanel || !cursorInCapture) {
                statusText_ = cursorOnPanel ? L"悬停面板，已暂停滚轮" : L"移回绿框内继续自动滚动";
                warningState_ = false;
                RenderPanel();
                return;
            }
            SendAutoScrollWheel();
            waitingForSettle_ = true;
            return;
        }

        // Capture settled frame after wheel scroll
        waitingForSettle_ = false;
        if (!CaptureRegionBgra(captureScratch_)) return;

        const StitchResult r = stitcher_.AppendFrame(captureScratch_);
        if (r.status == StitchStatus::Appended) {
            noChangeStreak_ = 0;
            warningState_ = false;
            statusText_ = L"自动滚动拼接中...";
            UpdatePreviewBitmap();
        } else if (r.status == StitchStatus::NoChange) {
            ++noChangeStreak_;
            if (noChangeStreak_ >= 3) {
                autoScroll_ = false;
                warningState_ = false;
                statusText_ = L"已到达底部，可点击完成";
                SetTimer(panelHwnd_, kScrollTimerId, 160, nullptr);
            }
        } else if (r.status == StitchStatus::OverlapLost) {
            wheelNotches_ = std::max(1, wheelNotches_ - 1);
            warningState_ = true;
            statusText_ = L"步幅偏大，已自动放慢";
        } else if (r.status == StitchStatus::MaxHeightReached) {
            autoScroll_ = false;
            warningState_ = true;
            statusText_ = L"已达最大高度上限";
            UpdatePreviewBitmap();
            SetTimer(panelHwnd_, kScrollTimerId, 160, nullptr);
        }
        RenderPanel();
        return;
    }

    // Manual scroll mode: continuously capture & stitch as the user scrolls manually!
    if (!CaptureRegionBgra(captureScratch_)) return;
    const StitchResult r = stitcher_.AppendFrame(captureScratch_);
    if (r.status == StitchStatus::Appended) {
        warningState_ = false;
        statusText_ = L"手动滚动拼接中...";
        UpdatePreviewBitmap();
        RenderPanel();
    } else if (r.status == StitchStatus::OverlapLost) {
        warningState_ = true;
        statusText_ = L"滚动过快，请略微回滚";
        RenderPanel();
    } else if (r.status == StitchStatus::MaxHeightReached) {
        warningState_ = true;
        statusText_ = L"已达最大高度上限";
        UpdatePreviewBitmap();
        RenderPanel();
    }
}

void ScrollCaptureSession::ToggleAutoScroll() {
    autoScroll_ = !autoScroll_;
    waitingForSettle_ = false;
    noChangeStreak_ = 0;
    warningState_ = false;
    if (autoScroll_) {
        // Wait until button click is released before placing cursor into capture pane
        cursorPlacedOnce_ = false;
        statusText_ = L"自动滚动中...";
        SetTimer(panelHwnd_, kScrollTimerId, 240, nullptr);
    } else {
        statusText_ = L"手动模式（滚轮继续拼接）";
        SetTimer(panelHwnd_, kScrollTimerId, 140, nullptr);
    }
    RenderPanel();
}

void ScrollCaptureSession::FinishToClipboard() {
    KillTimer(panelHwnd_, kScrollTimerId);
    RenderedSelection finalImg{};
    if (stitcher_.BuildFinalImage(finalImg)) {
        ImageExporter::CopyToClipboard(panelHwnd_, finalImg);
    }
    CancelAndClose();
}

void ScrollCaptureSession::FinishToSaveAs() {
    autoScroll_ = false;
    waitingForSettle_ = false;
    KillTimer(panelHwnd_, kScrollTimerId);

    RenderedSelection finalImg{};
    if (!stitcher_.BuildFinalImage(finalImg)) {
        return;
    }

    SetWindowPos(panelHwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    if (frameHwnd_) ShowWindow(frameHwnd_, SW_HIDE);

    inModalDialog_ = true;
    const bool saved = ImageExporter::SaveWithDialog(panelHwnd_, finalImg);
    inModalDialog_ = false;
    if (saved) {
        CancelAndClose();
    } else if (panelHwnd_) {
        SetWindowPos(panelHwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        if (frameHwnd_) ShowWindow(frameHwnd_, SW_SHOWNOACTIVATE);
        statusText_ = L"手动模式（滚轮继续拼接）";
        SetTimer(panelHwnd_, kScrollTimerId, 160, nullptr);
        RenderPanel();
    }
}

ScrollCaptureSession::PanelButton ScrollCaptureSession::HitTestPanelButton(D2D1_POINT_2F pt) const {
    if (PtInRectF(btnAutoRect_, pt)) return PanelButton::ToggleAuto;
    if (PtInRectF(btnSaveRect_, pt)) return PanelButton::SaveAs;
    if (PtInRectF(btnCancelRect_, pt)) return PanelButton::Cancel;
    if (PtInRectF(btnDoneRect_, pt)) return PanelButton::Done;
    return PanelButton::None;
}

LRESULT CALLBACK ScrollCaptureSession::PanelWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ScrollCaptureSession* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<ScrollCaptureSession*>(cs->lpCreateParams);
        if (self) {
            self->panelHwnd_ = hwnd;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<ScrollCaptureSession*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandlePanelMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT ScrollCaptureSession::HandlePanelMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            RenderPanel();
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_TIMER:
            if (wParam == kScrollTimerId) {
                OnCaptureTick();
                return 0;
            }
            break;

        case WM_SCROLL_KEY_CANCEL:
            CancelAndClose();
            return 0;

        case WM_SCROLL_KEY_FINISH:
            FinishToClipboard();
            return 0;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                CancelAndClose();
                return 0;
            }
            if (wParam == VK_RETURN) {
                FinishToClipboard();
                return 0;
            }
            break;

        case WM_MOUSEMOVE: {
            if (draggingPanel_) {
                POINT cur{};
                GetCursorPos(&cur);
                const int nx = dragStartWinPos_.x + (cur.x - dragStartCursor_.x);
                const int ny = dragStartWinPos_.y + (cur.y - dragStartCursor_.y);
                SetWindowPos(hwnd, nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            const D2D1_POINT_2F pt{
                static_cast<float>(GET_X_LPARAM(lParam)),
                static_cast<float>(GET_Y_LPARAM(lParam))};
            const PanelButton h = HitTestPanelButton(pt);
            if (h != hoveredBtn_) {
                hoveredBtn_ = h;
                RenderPanel();
            }
            return 0;
        }

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                POINT cur{};
                GetCursorPos(&cur);
                ScreenToClient(hwnd, &cur);
                const D2D1_POINT_2F pt{static_cast<float>(cur.x), static_cast<float>(cur.y)};
                if (HitTestPanelButton(pt) != PanelButton::None) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                } else if (PtInRectF(headerRect_, pt)) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                } else {
                    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                }
                return TRUE;
            }
            break;

        case WM_LBUTTONDOWN: {
            const D2D1_POINT_2F pt{
                static_cast<float>(GET_X_LPARAM(lParam)),
                static_cast<float>(GET_Y_LPARAM(lParam))};
            const PanelButton btn = HitTestPanelButton(pt);
            if (btn != PanelButton::None) {
                switch (btn) {
                    case PanelButton::ToggleAuto: ToggleAutoScroll(); break;
                    case PanelButton::SaveAs:     FinishToSaveAs(); break;
                    case PanelButton::Cancel:     CancelAndClose(); break;
                    case PanelButton::Done:       FinishToClipboard(); break;
                    default: break;
                }
                return 0;
            }
            if (PtInRectF(headerRect_, pt)) {
                draggingPanel_ = true;
                GetCursorPos(&dragStartCursor_);
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                dragStartWinPos_ = POINT{wr.left, wr.top};
                SetCapture(hwnd);
                return 0;
            }
            return 0;
        }

        case WM_LBUTTONUP:
            if (draggingPanel_) {
                draggingPanel_ = false;
                if (GetCapture() == hwnd) {
                    ReleaseCapture();
                }
                return 0;
            }
            break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ScrollCaptureSession::RenderPanel() {
    if (!renderTarget_ || !dwriteFactory_) return;

    const float s = uiScale_;
    const float w = static_cast<float>(panelW_);
    const float h = static_cast<float>(panelH_);

    renderTarget_->BeginDraw();
    renderTarget_->Clear(D2D1::ColorF(0.13f, 0.14f, 0.17f, 1.0f));

    ComPtr<ID2D1SolidColorBrush> borderBrush;
    ComPtr<ID2D1SolidColorBrush> cardBgBrush;
    ComPtr<ID2D1SolidColorBrush> greenBrush;
    ComPtr<ID2D1SolidColorBrush> greenHoverBrush;
    ComPtr<ID2D1SolidColorBrush> amberBrush;
    ComPtr<ID2D1SolidColorBrush> whiteBrush;
    ComPtr<ID2D1SolidColorBrush> mutedBrush;
    ComPtr<ID2D1SolidColorBrush> btnBgBrush;
    ComPtr<ID2D1SolidColorBrush> btnHoverBrush;
    ComPtr<ID2D1SolidColorBrush> cancelHoverBrush;

    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f), &borderBrush);
    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.08f, 0.09f, 0.11f, 1.0f), &cardBgBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0x07C160), &greenBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0x09D36B), &greenHoverBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0xFFC300), &amberBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0xF0F2F5), &whiteBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0x9AA0AA), &mutedBrush);
    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f), &btnBgBrush);
    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f), &btnHoverBrush);
    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.95f, 0.30f, 0.30f, 0.25f), &cancelHoverBrush);

    // Outer subtle border
    renderTarget_->DrawRectangle(D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f), borderBrush.Get(), 1.0f);

    // Header: Title + Status Dot + Live status text
    ComPtr<IDWriteTextFormat> titleFmt;
    ComPtr<IDWriteTextFormat> subFmt;
    ComPtr<IDWriteTextFormat> btnFmt;
    dwriteFactory_->CreateTextFormat(
        L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 13.0f * s, L"zh-CN", &titleFmt);
    dwriteFactory_->CreateTextFormat(
        L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 11.0f * s, L"zh-CN", &subFmt);
    dwriteFactory_->CreateTextFormat(
        L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 12.0f * s, L"zh-CN", &btnFmt);
    if (btnFmt) {
        btnFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        btnFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    const float pad = 12.0f * s;
    const float dotR = 4.2f * s;
    ID2D1SolidColorBrush* dotColor = warningState_ ? amberBrush.Get()
                                                   : (autoScroll_ ? greenBrush.Get() : mutedBrush.Get());
    renderTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pad + dotR, 18.0f * s), dotR, dotR), dotColor);

    if (titleFmt) {
        renderTarget_->DrawTextW(
            L"长截图预览", 5, titleFmt.Get(),
            D2D1::RectF(pad + 14.0f * s, 9.0f * s, w - pad, 28.0f * s), whiteBrush.Get());
    }
    if (subFmt) {
        renderTarget_->DrawTextW(
            statusText_.c_str(), static_cast<UINT32>(statusText_.size()), subFmt.Get(),
            D2D1::RectF(pad, 27.0f * s, w - pad, 45.0f * s),
            warningState_ ? amberBrush.Get() : mutedBrush.Get());
    }

    // Live stitched preview viewport
    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(previewRect_, 6.0f * s, 6.0f * s), cardBgBrush.Get());
    if (previewBitmap_ && previewBmpW_ > 0 && previewBmpH_ > 0) {
        const float boxW = previewRect_.right - previewRect_.left - 4.0f;
        const float boxH = previewRect_.bottom - previewRect_.top - 4.0f;
        const float scale = std::min(boxW / static_cast<float>(previewBmpW_), boxH / static_cast<float>(previewBmpH_));
        const float drawW = static_cast<float>(previewBmpW_) * scale;
        const float drawH = static_cast<float>(previewBmpH_) * scale;
        const float dx = previewRect_.left + 2.0f + (boxW - drawW) * 0.5f;
        const float dy = previewRect_.top + 2.0f + (boxH - drawH) * 0.5f;
        renderTarget_->DrawBitmap(
            previewBitmap_.Get(),
            D2D1::RectF(dx, dy, dx + drawW, dy + drawH),
            1.0f,
            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(previewRect_, 6.0f * s, 6.0f * s), borderBrush.Get(), 1.0f);

    // Dimensions & hint strip
    if (subFmt) {
        wchar_t statsBuf[80]{};
        std::swprintf(
            statsBuf, std::size(statsBuf),
            L"%d × %d px  ·  %d 帧",
            stitcher_.Width(), stitcher_.CurrentTotalHeight(), stitcher_.FrameCount());
        const float sy = previewRect_.bottom + 6.0f * s;
        renderTarget_->DrawTextW(
            statsBuf, static_cast<UINT32>(std::wcslen(statsBuf)), subFmt.Get(),
            D2D1::RectF(pad, sy, w - pad, sy + 16.0f * s), whiteBrush.Get());
        const wchar_t* hint = L"滚轮下滚拼接 · Enter 完成 · Esc 取消";
        renderTarget_->DrawTextW(
            hint, static_cast<UINT32>(std::wcslen(hint)), subFmt.Get(),
            D2D1::RectF(pad, sy + 16.0f * s, w - pad, sy + 32.0f * s), mutedBrush.Get());
    }

    // Buttons
    auto drawBtn = [&](const D2D1_RECT_F& r, PanelButton id, const wchar_t* label, bool primary, bool danger) {
        const bool hov = (hoveredBtn_ == id);
        ID2D1SolidColorBrush* bg = btnBgBrush.Get();
        if (primary) {
            bg = hov ? greenHoverBrush.Get() : greenBrush.Get();
        } else if (danger && hov) {
            bg = cancelHoverBrush.Get();
        } else if (hov) {
            bg = btnHoverBrush.Get();
        }
        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f * s, 6.0f * s), bg);
        if (!primary) {
            renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(r, 6.0f * s, 6.0f * s), borderBrush.Get(), 1.0f);
        }
        if (btnFmt) {
            renderTarget_->DrawTextW(label, static_cast<UINT32>(std::wcslen(label)), btnFmt.Get(), r, whiteBrush.Get());
        }
    };

    drawBtn(btnAutoRect_, PanelButton::ToggleAuto, autoScroll_ ? L"暂停自动" : L"自动滚动", false, false);
    drawBtn(btnSaveRect_, PanelButton::SaveAs, L"另存为", false, false);
    drawBtn(btnCancelRect_, PanelButton::Cancel, L"取消", false, true);
    drawBtn(btnDoneRect_, PanelButton::Done, L"✓ 完成复制", true, false);

    const HRESULT hr = renderTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        ReleasePanelD2DResources();
        CreatePanelD2DResources();
        UpdatePreviewBitmap();
    }
}

} // namespace justsnip

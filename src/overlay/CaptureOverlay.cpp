#include "overlay/CaptureOverlay.h"
#include "annotation/AnnotationRenderer.h"
#include "export/ImageExporter.h"
#include "ocr/NativeOcr.h"
#include "ocr/OcrResultDialog.h"

#include <commctrl.h>
#include <imm.h>
#include <shellscalingapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

namespace justsnip {

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kOverlayClassName[] = L"JustSnip_CaptureOverlay_WndClass";
constexpr UINT_PTR kToastTimerId = 1001;
constexpr UINT_PTR kCaretTimerId = 1002;
constexpr UINT WM_JUSTSNIP_OCR_DONE = WM_APP + 51;

struct OcrAsyncPayload {
    bool success = false;
    std::wstring text;
    std::wstring error;
};

HCURSOR CursorForHandle(EditHandle h) {
    switch (h) {
        case EditHandle::ResizeNW:
        case EditHandle::ResizeSE:
            return LoadCursorW(nullptr, IDC_SIZENWSE);
        case EditHandle::ResizeNE:
        case EditHandle::ResizeSW:
            return LoadCursorW(nullptr, IDC_SIZENESW);
        case EditHandle::ResizeN:
        case EditHandle::ResizeS:
            return LoadCursorW(nullptr, IDC_SIZENS);
        case EditHandle::ResizeE:
        case EditHandle::ResizeW:
            return LoadCursorW(nullptr, IDC_SIZEWE);
        case EditHandle::ArrowStart:
        case EditHandle::ArrowEnd:
            return LoadCursorW(nullptr, IDC_HAND);
        case EditHandle::MoveBody:
            return LoadCursorW(nullptr, IDC_SIZEALL);
        default:
            return LoadCursorW(nullptr, IDC_ARROW);
    }
}

} // namespace

CaptureOverlay::CaptureOverlay() = default;

CaptureOverlay::~CaptureOverlay() {
    CancelAndClose();
}

bool CaptureOverlay::StartCapture(
    HINSTANCE hInstance,
    HWND ownerWindow,
    OnClosedCallback onClosed,
    OnScrollCaptureCallback onScrollCapture) {
    if (hwnd_) {
        return false;
    }

    hInstance_ = hInstance;
    ownerWindow_ = ownerWindow;
    onClosed_ = std::move(onClosed);
    onScrollCapture_ = std::move(onScrollCapture);
    closing_ = false;
    ocrBusy_ = false;
    toastVisible_ = false;
    toastMessage_.clear();

    // Phase 1: Capture the frozen desktop & Z-order window snapshot BEFORE showing any UI!
    if (!ScreenCapture::CaptureVirtualScreen(frame_)) {
        return false;
    }
    windowDetector_.CaptureSnapshot(
        frame_.originX,
        frame_.originY,
        frame_.width,
        frame_.height,
        frame_.monitorRects);

    annotations_.Clear();
    mode_ = OverlayMode::HoveringWindow;
    preferChildWindow_ = true;
    activeTool_ = ToolType::None;
    hasDraftAnnotation_ = false;

    POINT screenCursor{};
    GetCursorPos(&screenCursor);
    cursorPt_ = D2D1::Point2F(
        static_cast<float>(screenCursor.x - frame_.originX),
        static_cast<float>(screenCursor.y - frame_.originY));
    const RECT initialHover = windowDetector_.HitTest(
        static_cast<int>(cursorPt_.x), static_cast<int>(cursorPt_.y), preferChildWindow_);
    hoveredWindowRect_ = D2D1::RectF(
        static_cast<float>(initialHover.left),
        static_cast<float>(initialHover.top),
        static_cast<float>(initialHover.right),
        static_cast<float>(initialHover.bottom));

    // Register window class once
    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = hInstance_;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = kOverlayClassName;
        RegisterClassExW(&wc);
        classRegistered = true;
    }

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kOverlayClassName,
        L"JustSnip Capture Overlay",
        WS_POPUP,
        frame_.originX,
        frame_.originY,
        frame_.width,
        frame_.height,
        nullptr,
        nullptr,
        hInstance_,
        this);

    if (!hwnd_) {
        frame_.Clear();
        windowDetector_.Clear();
        return false;
    }

    if (!CreateDirect2DResources()) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        frame_.Clear();
        windowDetector_.Clear();
        return false;
    }

    // Disable IME until user activates Text editing so hotkeys (C/Esc/Shift) are never intercepted
    ImmAssociateContextEx(hwnd_, nullptr, 0);

    // Paint initial frame immediately before showing to guarantee zero flash
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    RenderFrame();
    return true;
}

void CaptureOverlay::CancelAndClose() {
    if (closing_) return;
    closing_ = true;

    CommitTextEdit(false);

    if (hwnd_) {
        KillTimer(hwnd_, kToastTimerId);
        KillTimer(hwnd_, kCaretTimerId);
        HWND h = hwnd_;
        hwnd_ = nullptr;
        ReleaseDirect2DResources();
        DestroyWindow(h);
    } else {
        ReleaseDirect2DResources();
    }

    annotations_.Clear();
    windowDetector_.Clear();
    frame_.Clear();

    // Trim working set so idle memory returns immediately to < 8 MB
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    auto cb = std::move(onClosed_);
    onClosed_ = nullptr;
    closing_ = false;
    if (cb) {
        cb();
    }
}

bool CaptureOverlay::CreateDirect2DResources() {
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
        96.0f); // 1:1 physical pixel mapping across all monitors and DPI scales!

    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(
        hwnd_,
        D2D1::SizeU(static_cast<UINT32>(frame_.width), static_cast<UINT32>(frame_.height)),
        D2D1_PRESENT_OPTIONS_IMMEDIATELY);

    if (FAILED(d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &renderTarget_))) {
        return false;
    }
    renderTarget_->SetDpi(96.0f, 96.0f);
    renderTarget_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    D2D1_BITMAP_PROPERTIES bmpProps = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        96.0f,
        96.0f);
    if (FAILED(renderTarget_->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(frame_.width), static_cast<UINT32>(frame_.height)),
            frame_.pixels.data(),
            static_cast<UINT32>(frame_.stride),
            bmpProps,
            &desktopBitmap_))) {
        return false;
    }

    return true;
}

void CaptureOverlay::ReleaseDirect2DResources() {
    mosaicBrush_.Reset();
    mosaicBitmap_.Reset();
    desktopBitmap_.Reset();
    renderTarget_.Reset();
}

void CaptureOverlay::EnsureMosaicBitmap() {
    if (mosaicBrush_ || !renderTarget_ || !frame_.IsValid()) {
        return;
    }
    frame_.EnsureMosaic(12);
    D2D1_BITMAP_PROPERTIES bmpProps = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        96.0f,
        96.0f);
    if (SUCCEEDED(renderTarget_->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(frame_.width), static_cast<UINT32>(frame_.height)),
            frame_.mosaicPixels.data(),
            static_cast<UINT32>(frame_.stride),
            bmpProps,
            &mosaicBitmap_))) {
        renderTarget_->CreateBitmapBrush(
            mosaicBitmap_.Get(),
            D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR),
            &mosaicBrush_);
    }
}

float CaptureOverlay::GetUiScaleAt(D2D1_POINT_2F pt) const {
    POINT screenPt{
        static_cast<LONG>(pt.x) + frame_.originX,
        static_cast<LONG>(pt.y) + frame_.originY};
    HMONITOR hMon = MonitorFromPoint(screenPt, MONITOR_DEFAULTTONEAREST);
    UINT dpiX = 96, dpiY = 96;
    if (hMon && SUCCEEDED(GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY))) {
        return std::clamp(static_cast<float>(dpiX) / 96.0f, 1.0f, 2.5f);
    }
    return 1.0f;
}

void CaptureOverlay::UpdateToolbarLayout() {
    if (mode_ == OverlayMode::HoveringWindow || mode_ == OverlayMode::PendingClickOrDrag ||
        mode_ == OverlayMode::CreatingSelection) {
        return;
    }
    const D2D1_POINT_2F anchor{
        (selectionRect_.left + selectionRect_.right) * 0.5f,
        (selectionRect_.top + selectionRect_.bottom) * 0.5f};
    const RECT monRect = frame_.FindMonitorRectAt(static_cast<int>(anchor.x), static_cast<int>(anchor.y));
    const float uiScale = GetUiScaleAt(anchor);

    const Annotation* selAnn = annotations_.GetSelected();
    const bool showSubBar = (activeTool_ != ToolType::None) || (selAnn != nullptr);
    bool showColors = true;
    if (activeTool_ == ToolType::Mosaic && (!selAnn || selAnn->kind == AnnotationKind::Mosaic)) {
        showColors = false;
    }
    toolbar_.Layout(selectionRect_, monRect, uiScale, showSubBar, showColors);
}

D2D1_RECT_F CaptureOverlay::ClampSelectionToScreen(D2D1_RECT_F r) const {
    r = NormalizeRectF(r);
    r.left = std::clamp(r.left, 0.0f, static_cast<float>(frame_.width));
    r.right = std::clamp(r.right, 0.0f, static_cast<float>(frame_.width));
    r.top = std::clamp(r.top, 0.0f, static_cast<float>(frame_.height));
    r.bottom = std::clamp(r.bottom, 0.0f, static_cast<float>(frame_.height));
    return r;
}

RECT CaptureOverlay::GetSelectionPixelRect() const {
    const D2D1_RECT_F r = ClampSelectionToScreen(selectionRect_);
    RECT out{};
    out.left = static_cast<LONG>(std::floor(r.left));
    out.top = static_cast<LONG>(std::floor(r.top));
    out.right = static_cast<LONG>(std::ceil(r.right));
    out.bottom = static_cast<LONG>(std::ceil(r.bottom));
    return out;
}

EditHandle CaptureOverlay::HitTestSelectionHandles(D2D1_POINT_2F pt, float uiScale) const {
    const float rad = 8.0f * uiScale;
    const float radSq = rad * rad;
    const auto pts = AnnotationManager::GetRectHandles(selectionRect_);
    static constexpr EditHandle kMap[8] = {
        EditHandle::ResizeNW, EditHandle::ResizeN, EditHandle::ResizeNE, EditHandle::ResizeE,
        EditHandle::ResizeSE, EditHandle::ResizeS, EditHandle::ResizeSW, EditHandle::ResizeW};
    for (size_t i = 0; i < pts.size(); ++i) {
        const float dx = pt.x - pts[i].x;
        const float dy = pt.y - pts[i].y;
        if (dx * dx + dy * dy <= radSq) {
            return kMap[i];
        }
    }
    return EditHandle::None;
}

LRESULT CALLBACK CaptureOverlay::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    CaptureOverlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<CaptureOverlay*>(cs->lpCreateParams);
        if (self) {
            self->hwnd_ = hwnd;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<CaptureOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CaptureOverlay::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            RenderFrame();
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            const D2D1_POINT_2F pt{
                static_cast<float>(GET_X_LPARAM(lParam)),
                static_cast<float>(GET_Y_LPARAM(lParam))};
            OnMouseMove(pt);
            return 0;
        }

        case WM_LBUTTONDOWN: {
            const D2D1_POINT_2F pt{
                static_cast<float>(GET_X_LPARAM(lParam)),
                static_cast<float>(GET_Y_LPARAM(lParam))};
            OnLButtonDown(pt);
            return 0;
        }

        case WM_LBUTTONUP: {
            const D2D1_POINT_2F pt{
                static_cast<float>(GET_X_LPARAM(lParam)),
                static_cast<float>(GET_Y_LPARAM(lParam))};
            OnLButtonUp(pt);
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            const D2D1_POINT_2F pt{
                static_cast<float>(GET_X_LPARAM(lParam)),
                static_cast<float>(GET_Y_LPARAM(lParam))};
            OnLButtonDblClk(pt);
            return 0;
        }

        case WM_RBUTTONUP: {
            const D2D1_POINT_2F pt{
                static_cast<float>(GET_X_LPARAM(lParam)),
                static_cast<float>(GET_Y_LPARAM(lParam))};
            OnRButtonUp(pt);
            return 0;
        }

        case WM_MOUSEWHEEL: {
            if (mode_ == OverlayMode::HoveringWindow) {
                preferChildWindow_ = !preferChildWindow_;
                const RECT r = windowDetector_.HitTest(
                    static_cast<int>(cursorPt_.x), static_cast<int>(cursorPt_.y), preferChildWindow_);
                hoveredWindowRect_ = D2D1::RectF(
                    static_cast<float>(r.left), static_cast<float>(r.top),
                    static_cast<float>(r.right), static_cast<float>(r.bottom));
                RenderFrame();
            }
            return 0;
        }

        case WM_KEYDOWN:
            if (isEditingText_) {
                if (!imeCompText_.empty()) {
                    return DefWindowProcW(hwnd, msg, wParam, lParam);
                }
                OnTextKeyDown(wParam);
            } else {
                OnKeyDown(wParam);
            }
            return 0;

        case WM_CHAR:
            if (isEditingText_) {
                OnTextChar(static_cast<wchar_t>(wParam));
                return 0;
            }
            break;

        case WM_IME_SETCONTEXT:
            // Hide legacy Windows floating composition box; we render live IME text transparently in Direct2D
            lParam &= ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
            return DefWindowProcW(hwnd, msg, wParam, lParam);

        case WM_IME_STARTCOMPOSITION:
            if (isEditingText_) {
                UpdateImeWindowPos();
                return 0;
            }
            break;

        case WM_IME_COMPOSITION:
            if (isEditingText_) {
                OnImeComposition(hwnd, lParam);
                return 0;
            }
            break;

        case WM_IME_ENDCOMPOSITION:
            if (isEditingText_) {
                imeCompText_.clear();
                RenderFrame();
                return 0;
            }
            break;

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                UpdateCursor(cursorPt_);
                return TRUE;
            }
            break;

        case WM_TIMER: {
            if (wParam == kToastTimerId) {
                KillTimer(hwnd_, kToastTimerId);
                toastVisible_ = false;
                RenderFrame();
                return 0;
            }
            if (wParam == kCaretTimerId && isEditingText_) {
                caretVisible_ = !caretVisible_;
                RenderFrame();
                return 0;
            }
            break;
        }

        case WM_JUSTSNIP_OCR_DONE: {
            ocrBusy_ = false;
            auto* payload = reinterpret_cast<OcrAsyncPayload*>(lParam);
            if (payload) {
                const bool ok = payload->success;
                std::wstring resultText = std::move(payload->text);
                std::wstring err = std::move(payload->error);
                delete payload;

                if (ok && !resultText.empty()) {
                    // Close overlay cleanly and display the extracted OCR text dialog
                    HINSTANCE inst = hInstance_;
                    HWND owner = ownerWindow_;
                    CancelAndClose();
                    OcrResultDialog::Show(inst, owner, resultText);
                } else {
                    ShowToast(err.empty() ? L"未在选区内识别到文字" : err, 2000);
                    RenderFrame();
                }
            }
            return 0;
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void CaptureOverlay::UpdateCursor(D2D1_POINT_2F pt) {
    if (isEditingText_) {
        if (toolbar_.HitTestBounds(pt)) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
        } else if (pt.x >= textEditBoxRect_.left && pt.x <= textEditBoxRect_.right &&
                   pt.y >= textEditBoxRect_.top && pt.y <= textEditBoxRect_.bottom) {
            SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
        } else {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        }
        return;
    }

    if (mode_ == OverlayMode::HoveringWindow ||
        mode_ == OverlayMode::PendingClickOrDrag ||
        mode_ == OverlayMode::CreatingSelection) {
        SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        return;
    }

    if (toolbar_.HitTestBounds(pt)) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return;
    }

    const float uiScale = GetUiScaleAt(pt);

    if (mode_ == OverlayMode::ResizingSelection || mode_ == OverlayMode::EditingAnnotation) {
        SetCursor(CursorForHandle(activeDragHandle_));
        return;
    }
    if (mode_ == OverlayMode::MovingSelection) {
        SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        return;
    }

    // Check existing annotation handles / bodies for secondary editing
    const HitResult annHit = annotations_.HitTest(pt, 8.0f * uiScale, 7.0f * uiScale);
    if (annHit.Hit()) {
        SetCursor(CursorForHandle(annHit.handle));
        return;
    }

    // Check selection crop handles
    const EditHandle selH = HitTestSelectionHandles(pt, uiScale);
    if (selH != EditHandle::None) {
        SetCursor(CursorForHandle(selH));
        return;
    }

    const bool insideSel = pt.x >= selectionRect_.left && pt.x <= selectionRect_.right &&
                           pt.y >= selectionRect_.top && pt.y <= selectionRect_.bottom;
    if (insideSel) {
        if (activeTool_ == ToolType::None) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        } else if (activeTool_ == ToolType::Text) {
            SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
        } else {
            SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        }
        return;
    }

    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
}

void CaptureOverlay::OnLButtonDown(D2D1_POINT_2F pt) {
    cursorPt_ = pt;

    if (isEditingText_) {
        // 1. Clicking sub-bar size/color while typing updates active text live without closing it!
        if (toolbar_.HitTestBounds(pt)) {
            const ToolbarHit hit = toolbar_.HitTest(pt);
            if (hit.sizeTier >= 0) {
                activeSizeTier_ = hit.sizeTier;
                textEditSizeTier_ = hit.sizeTier;
                textEditFontSize_ = FontSizeForTier(hit.sizeTier);
                ResetCaretBlink();
                UpdateImeWindowPos();
                RenderFrame();
                return;
            }
            if (hit.colorIndex >= 0) {
                activeColorIndex_ = hit.colorIndex;
                textEditColor_ = ColorFromHex(kWeChatPalette[activeColorIndex_].hex);
                RenderFrame();
                return;
            }
            // Any main toolbar button click commits text first, then runs the action below
            CommitTextEdit(true);
        } else if (pt.x >= textEditBoxRect_.left && pt.x <= textEditBoxRect_.right &&
                   pt.y >= textEditBoxRect_.top && pt.y <= textEditBoxRect_.bottom) {
            // Clicking inside active text box repositions the caret
            ComPtr<IDWriteTextLayout> layout;
            D2D1_RECT_F box{};
            D2D1_POINT_2F cPt{};
            float cH = 0.0f;
            if (BuildActiveTextLayout(layout, box, cPt, cH) && layout) {
                BOOL isTrailing = FALSE;
                BOOL isInside = FALSE;
                DWRITE_HIT_TEST_METRICS htm{};
                const float lx = pt.x - (textEditOrigin_.x + 4.0f);
                const float ly = pt.y - (textEditOrigin_.y + 2.0f);
                if (SUCCEEDED(layout->HitTestPoint(lx, ly, &isTrailing, &isInside, &htm))) {
                    size_t pos = static_cast<size_t>(htm.textPosition + (isTrailing ? htm.length : 0));
                    caretPos_ = std::min(pos, editingText_.size());
                    ResetCaretBlink();
                    UpdateImeWindowPos();
                    RenderFrame();
                }
            }
            return;
        } else {
            const bool hadText = editingText_.find_first_not_of(L" \t\r\n") != std::wstring::npos;
            CommitTextEdit(true);
            // WeChat UX: clicking empty space outside after typing simply finishes the text box
            if (hadText && activeTool_ == ToolType::Text) {
                return;
            }
        }
    }

    if (mode_ == OverlayMode::HoveringWindow) {
        dragStartPt_ = pt;
        mode_ = OverlayMode::PendingClickOrDrag;
        SetCapture(hwnd_);
        return;
    }

    if (mode_ != OverlayMode::Selected) {
        return;
    }

    // 1. Check floating toolbar / sub-bar clicks
    if (toolbar_.HitTestBounds(pt)) {
        const ToolbarHit hit = toolbar_.HitTest(pt);
        if (hit.action != ToolbarAction::None) {
            ExecuteToolbarAction(hit.action);
        } else if (hit.sizeTier >= 0) {
            activeSizeTier_ = hit.sizeTier;
            if (annotations_.UpdateSelectedSizeTier(activeSizeTier_)) {
                // Re-measure text bounds if a text annotation changed font size
                if (Annotation* sel = annotations_.FindById(annotations_.SelectedId())) {
                    if (sel->kind == AnnotationKind::Text) {
                        sel->bounds = AnnotationRenderer::MeasureTextBounds(
                            dwriteFactory_.Get(),
                            sel->text,
                            sel->fontSize,
                            D2D1::Point2F(sel->bounds.left, sel->bounds.top));
                    }
                }
            }
            RenderFrame();
        } else if (hit.colorIndex >= 0) {
            activeColorIndex_ = hit.colorIndex;
            annotations_.UpdateSelectedColor(ColorFromHex(kWeChatPalette[activeColorIndex_].hex));
            RenderFrame();
        }
        return;
    }

    const float uiScale = GetUiScaleAt(pt);

    // 2. Check existing annotations (handles first, then bodies) for secondary editing!
    const HitResult annHit = annotations_.HitTest(pt, 8.0f * uiScale, 7.0f * uiScale);
    if (annHit.Hit()) {
        annotations_.BeginInteractiveEdit(annHit.annotationId);
        // Sync sub-bar swatch/size highlight to the selected annotation
        if (const Annotation* sel = annotations_.GetSelected()) {
            activeSizeTier_ = sel->sizeTier;
            for (int i = 0; i < static_cast<int>(kWeChatPalette.size()); ++i) {
                const D2D1_COLOR_F c = ColorFromHex(kWeChatPalette[i].hex);
                if (std::fabs(c.r - sel->color.r) < 0.02f &&
                    std::fabs(c.g - sel->color.g) < 0.02f &&
                    std::fabs(c.b - sel->color.b) < 0.02f) {
                    activeColorIndex_ = i;
                    break;
                }
            }
        }
        activeDragHandle_ = annHit.handle;
        dragStartPt_ = pt;
        mode_ = OverlayMode::EditingAnnotation;
        UpdateToolbarLayout();
        SetCapture(hwnd_);
        RenderFrame();
        return;
    }

    // Clicked away from any existing annotation -> clear annotation selection
    if (annotations_.SelectedId() != 0) {
        annotations_.ClearSelection();
        UpdateToolbarLayout();
    }

    // 3. Check the 8 selection crop resize handles
    const EditHandle selHandle = HitTestSelectionHandles(pt, uiScale);
    if (selHandle != EditHandle::None) {
        activeDragHandle_ = selHandle;
        dragStartPt_ = pt;
        dragInitialSelection_ = selectionRect_;
        mode_ = OverlayMode::ResizingSelection;
        SetCapture(hwnd_);
        return;
    }

    // 4. Inside selection: draw active tool OR move selection
    const bool insideSel = pt.x >= selectionRect_.left && pt.x <= selectionRect_.right &&
                           pt.y >= selectionRect_.top && pt.y <= selectionRect_.bottom;
    if (!insideSel) {
        RenderFrame();
        return;
    }

    if (activeTool_ == ToolType::None) {
        dragStartPt_ = pt;
        dragInitialSelection_ = selectionRect_;
        mode_ = OverlayMode::MovingSelection;
        SetCapture(hwnd_);
        return;
    }

    if (activeTool_ == ToolType::Text) {
        BeginTextEdit(pt, 0);
        return;
    }

    // Start drawing a new annotation draft
    draftAnnotation_ = Annotation{};
    draftAnnotation_.color = ColorFromHex(kWeChatPalette[activeColorIndex_].hex);
    draftAnnotation_.sizeTier = activeSizeTier_;
    draftAnnotation_.strokeWidth = (activeTool_ == ToolType::Mosaic)
        ? MosaicWidthForTier(activeSizeTier_)
        : ShapeStrokeForTier(activeSizeTier_);

    switch (activeTool_) {
        case ToolType::Rect:
            draftAnnotation_.kind = AnnotationKind::Rect;
            draftAnnotation_.bounds = D2D1::RectF(pt.x, pt.y, pt.x, pt.y);
            break;
        case ToolType::Ellipse:
            draftAnnotation_.kind = AnnotationKind::Ellipse;
            draftAnnotation_.bounds = D2D1::RectF(pt.x, pt.y, pt.x, pt.y);
            break;
        case ToolType::Arrow:
            draftAnnotation_.kind = AnnotationKind::Arrow;
            draftAnnotation_.startPt = pt;
            draftAnnotation_.endPt = pt;
            break;
        case ToolType::Pen:
            draftAnnotation_.kind = AnnotationKind::Pen;
            draftAnnotation_.points.push_back(pt);
            break;
        case ToolType::Mosaic:
            EnsureMosaicBitmap();
            draftAnnotation_.kind = AnnotationKind::Mosaic;
            draftAnnotation_.points.push_back(pt);
            break;
        default:
            return;
    }

    hasDraftAnnotation_ = true;
    dragStartPt_ = pt;
    mode_ = OverlayMode::DrawingAnnotation;
    SetCapture(hwnd_);
    RenderFrame();
}

void CaptureOverlay::OnMouseMove(D2D1_POINT_2F pt) {
    cursorPt_ = pt;

    switch (mode_) {
        case OverlayMode::HoveringWindow: {
            const RECT r = windowDetector_.HitTest(
                static_cast<int>(pt.x), static_cast<int>(pt.y), preferChildWindow_);
            hoveredWindowRect_ = D2D1::RectF(
                static_cast<float>(r.left), static_cast<float>(r.top),
                static_cast<float>(r.right), static_cast<float>(r.bottom));
            RenderFrame();
            break;
        }

        case OverlayMode::PendingClickOrDrag: {
            if (std::hypot(pt.x - dragStartPt_.x, pt.y - dragStartPt_.y) >= 4.0f) {
                mode_ = OverlayMode::CreatingSelection;
                selectionRect_ = ClampSelectionToScreen(D2D1::RectF(dragStartPt_.x, dragStartPt_.y, pt.x, pt.y));
                RenderFrame();
            }
            break;
        }

        case OverlayMode::CreatingSelection: {
            D2D1_POINT_2F end = pt;
            if (GetKeyState(VK_SHIFT) & 0x8000) {
                const float dx = end.x - dragStartPt_.x;
                const float dy = end.y - dragStartPt_.y;
                const float side = std::max(std::fabs(dx), std::fabs(dy));
                end.x = dragStartPt_.x + (dx < 0 ? -side : side);
                end.y = dragStartPt_.y + (dy < 0 ? -side : side);
            }
            selectionRect_ = ClampSelectionToScreen(D2D1::RectF(dragStartPt_.x, dragStartPt_.y, end.x, end.y));
            RenderFrame();
            break;
        }

        case OverlayMode::MovingSelection: {
            float dx = pt.x - dragStartPt_.x;
            float dy = pt.y - dragStartPt_.y;
            const float selW = dragInitialSelection_.right - dragInitialSelection_.left;
            const float selH = dragInitialSelection_.bottom - dragInitialSelection_.top;
            float newL = std::clamp(dragInitialSelection_.left + dx, 0.0f, static_cast<float>(frame_.width) - selW);
            float newT = std::clamp(dragInitialSelection_.top + dy, 0.0f, static_cast<float>(frame_.height) - selH);
            selectionRect_ = D2D1::RectF(newL, newT, newL + selW, newT + selH);
            UpdateToolbarLayout();
            RenderFrame();
            break;
        }

        case OverlayMode::ResizingSelection: {
            const float dx = pt.x - dragStartPt_.x;
            const float dy = pt.y - dragStartPt_.y;
            D2D1_RECT_F r = dragInitialSelection_;
            switch (activeDragHandle_) {
                case EditHandle::ResizeNW: r.left += dx; r.top += dy; break;
                case EditHandle::ResizeN:  r.top += dy; break;
                case EditHandle::ResizeNE: r.right += dx; r.top += dy; break;
                case EditHandle::ResizeE:  r.right += dx; break;
                case EditHandle::ResizeSE: r.right += dx; r.bottom += dy; break;
                case EditHandle::ResizeS:  r.bottom += dy; break;
                case EditHandle::ResizeSW: r.left += dx; r.bottom += dy; break;
                case EditHandle::ResizeW:  r.left += dx; break;
                default: break;
            }
            selectionRect_ = ClampSelectionToScreen(r);
            UpdateToolbarLayout();
            RenderFrame();
            break;
        }

        case OverlayMode::DrawingAnnotation: {
            if (!hasDraftAnnotation_) break;
            // Clamp drawing points inside selection rect
            D2D1_POINT_2F clamped{
                std::clamp(pt.x, selectionRect_.left, selectionRect_.right),
                std::clamp(pt.y, selectionRect_.top, selectionRect_.bottom)};

            if (draftAnnotation_.kind == AnnotationKind::Rect ||
                draftAnnotation_.kind == AnnotationKind::Ellipse) {
                if (GetKeyState(VK_SHIFT) & 0x8000) {
                    const float dx = clamped.x - dragStartPt_.x;
                    const float dy = clamped.y - dragStartPt_.y;
                    const float side = std::max(std::fabs(dx), std::fabs(dy));
                    clamped.x = dragStartPt_.x + (dx < 0 ? -side : side);
                    clamped.y = dragStartPt_.y + (dy < 0 ? -side : side);
                }
                draftAnnotation_.bounds = NormalizeRectF(
                    D2D1::RectF(dragStartPt_.x, dragStartPt_.y, clamped.x, clamped.y));
            } else if (draftAnnotation_.kind == AnnotationKind::Arrow) {
                draftAnnotation_.endPt = clamped;
            } else if (draftAnnotation_.kind == AnnotationKind::Pen ||
                       draftAnnotation_.kind == AnnotationKind::Mosaic) {
                if (draftAnnotation_.points.empty() ||
                    std::hypot(clamped.x - draftAnnotation_.points.back().x,
                               clamped.y - draftAnnotation_.points.back().y) >= 2.0f) {
                    draftAnnotation_.points.push_back(clamped);
                }
            }
            RenderFrame();
            break;
        }

        case OverlayMode::EditingAnnotation: {
            const bool keepAspect = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            annotations_.ApplyInteractiveDrag(
                activeDragHandle_,
                pt.x - dragStartPt_.x,
                pt.y - dragStartPt_.y,
                keepAspect);
            RenderFrame();
            break;
        }

        case OverlayMode::Selected: {
            toolbar_.UpdateHover(pt);
            UpdateCursor(pt);
            RenderFrame();
            break;
        }
    }
}

void CaptureOverlay::OnLButtonUp(D2D1_POINT_2F pt) {
    cursorPt_ = pt;
    if (GetCapture() == hwnd_) {
        ReleaseCapture();
    }

    switch (mode_) {
        case OverlayMode::PendingClickOrDrag: {
            // Quick single click confirmed hovered window!
            selectionRect_ = ClampSelectionToScreen(hoveredWindowRect_);
            if ((selectionRect_.right - selectionRect_.left) >= 4.0f &&
                (selectionRect_.bottom - selectionRect_.top) >= 4.0f) {
                mode_ = OverlayMode::Selected;
                UpdateToolbarLayout();
            } else {
                mode_ = OverlayMode::HoveringWindow;
            }
            RenderFrame();
            break;
        }

        case OverlayMode::CreatingSelection: {
            if ((selectionRect_.right - selectionRect_.left) >= 4.0f &&
                (selectionRect_.bottom - selectionRect_.top) >= 4.0f) {
                mode_ = OverlayMode::Selected;
                UpdateToolbarLayout();
            } else {
                mode_ = OverlayMode::HoveringWindow;
            }
            RenderFrame();
            break;
        }

        case OverlayMode::MovingSelection:
        case OverlayMode::ResizingSelection: {
            if ((selectionRect_.right - selectionRect_.left) < 6.0f) {
                selectionRect_.right = std::min(static_cast<float>(frame_.width), selectionRect_.left + 6.0f);
            }
            if ((selectionRect_.bottom - selectionRect_.top) < 6.0f) {
                selectionRect_.bottom = std::min(static_cast<float>(frame_.height), selectionRect_.top + 6.0f);
            }
            mode_ = OverlayMode::Selected;
            UpdateToolbarLayout();
            RenderFrame();
            break;
        }

        case OverlayMode::DrawingAnnotation: {
            if (hasDraftAnnotation_) {
                bool valid = false;
                if (draftAnnotation_.kind == AnnotationKind::Rect ||
                    draftAnnotation_.kind == AnnotationKind::Ellipse) {
                    valid = (draftAnnotation_.bounds.right - draftAnnotation_.bounds.left) >= 4.0f ||
                            (draftAnnotation_.bounds.bottom - draftAnnotation_.bounds.top) >= 4.0f;
                } else if (draftAnnotation_.kind == AnnotationKind::Arrow) {
                    valid = std::hypot(
                        draftAnnotation_.endPt.x - draftAnnotation_.startPt.x,
                        draftAnnotation_.endPt.y - draftAnnotation_.startPt.y) >= 6.0f;
                } else if (draftAnnotation_.kind == AnnotationKind::Pen ||
                           draftAnnotation_.kind == AnnotationKind::Mosaic) {
                    valid = !draftAnnotation_.points.empty();
                }
                if (valid) {
                    annotations_.AddAnnotation(std::move(draftAnnotation_));
                }
                hasDraftAnnotation_ = false;
            }
            mode_ = OverlayMode::Selected;
            RenderFrame();
            break;
        }

        case OverlayMode::EditingAnnotation: {
            annotations_.EndInteractiveEdit(true);
            activeDragHandle_ = EditHandle::None;
            mode_ = OverlayMode::Selected;
            RenderFrame();
            break;
        }

        default:
            break;
    }
}

void CaptureOverlay::OnLButtonDblClk(D2D1_POINT_2F pt) {
    if (mode_ != OverlayMode::Selected) return;
    if (isEditingText_) return;
    if (toolbar_.HitTestBounds(pt)) return;

    const float uiScale = GetUiScaleAt(pt);
    const HitResult hit = annotations_.HitTest(pt, 8.0f * uiScale, 7.0f * uiScale);
    if (hit.Hit()) {
        if (const Annotation* ann = annotations_.FindById(hit.annotationId)) {
            if (ann->kind == AnnotationKind::Text) {
                BeginTextEdit(D2D1::Point2F(ann->bounds.left, ann->bounds.top), ann->id);
                return;
            }
        }
    }

    const bool insideSel = pt.x >= selectionRect_.left && pt.x <= selectionRect_.right &&
                           pt.y >= selectionRect_.top && pt.y <= selectionRect_.bottom;
    if (insideSel) {
        CompleteToClipboard();
    }
}

void CaptureOverlay::OnRButtonUp(D2D1_POINT_2F /*pt*/) {
    if (isEditingText_) {
        CommitTextEdit(true);
        return;
    }
    if (mode_ == OverlayMode::HoveringWindow) {
        CancelAndClose();
        return;
    }
    // WeChat UX: right-click while selected clears selection back to window hover
    annotations_.Clear();
    hasDraftAnnotation_ = false;
    activeTool_ = ToolType::None;
    mode_ = OverlayMode::HoveringWindow;
    const RECT r = windowDetector_.HitTest(
        static_cast<int>(cursorPt_.x), static_cast<int>(cursorPt_.y), preferChildWindow_);
    hoveredWindowRect_ = D2D1::RectF(
        static_cast<float>(r.left), static_cast<float>(r.top),
        static_cast<float>(r.right), static_cast<float>(r.bottom));
    RenderFrame();
}

void CaptureOverlay::OnKeyDown(WPARAM vk) {
    if (isEditingText_) {
        return;
    }

    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    if (vk == VK_ESCAPE) {
        CancelAndClose();
        return;
    }

    if (vk == VK_RETURN && mode_ == OverlayMode::Selected) {
        CompleteToClipboard();
        return;
    }

    if (ctrl && vk == 'Z') {
        if (shift ? annotations_.Redo() : annotations_.Undo()) {
            UpdateToolbarLayout();
            RenderFrame();
        }
        return;
    }
    if (ctrl && vk == 'Y') {
        if (annotations_.Redo()) {
            UpdateToolbarLayout();
            RenderFrame();
        }
        return;
    }
    if (ctrl && vk == 'S' && mode_ == OverlayMode::Selected) {
        CompleteToSaveAs();
        return;
    }
    if (!ctrl && vk == 'L' && mode_ == OverlayMode::Selected) {
        StartScrollCapture();
        return;
    }
    if (ctrl && vk == 'C' && mode_ == OverlayMode::Selected) {
        CompleteToClipboard();
        return;
    }

    if ((vk == VK_DELETE || vk == VK_BACK) && mode_ == OverlayMode::Selected) {
        if (annotations_.DeleteSelected()) {
            UpdateToolbarLayout();
            RenderFrame();
        }
        return;
    }

    if (!ctrl && vk == 'C' && (mode_ == OverlayMode::HoveringWindow || mode_ == OverlayMode::CreatingSelection || mode_ == OverlayMode::ResizingSelection)) {
        CopyHoveredPixelColor();
        return;
    }

    if (vk == VK_SHIFT && (mode_ == OverlayMode::HoveringWindow || mode_ == OverlayMode::CreatingSelection)) {
        showHexColor_ = !showHexColor_;
        RenderFrame();
        return;
    }

    if (vk == VK_TAB && mode_ == OverlayMode::HoveringWindow) {
        preferChildWindow_ = !preferChildWindow_;
        const RECT r = windowDetector_.HitTest(
            static_cast<int>(cursorPt_.x), static_cast<int>(cursorPt_.y), preferChildWindow_);
        hoveredWindowRect_ = D2D1::RectF(
            static_cast<float>(r.left), static_cast<float>(r.top),
            static_cast<float>(r.right), static_cast<float>(r.bottom));
        RenderFrame();
        return;
    }

    // 1-pixel precision nudge with arrow keys
    if (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN) {
        const float dx = (vk == VK_LEFT) ? -1.0f : (vk == VK_RIGHT ? 1.0f : 0.0f);
        const float dy = (vk == VK_UP) ? -1.0f : (vk == VK_DOWN ? 1.0f : 0.0f);
        if (mode_ == OverlayMode::HoveringWindow) {
            POINT p{};
            GetCursorPos(&p);
            SetCursorPos(p.x + static_cast<int>(dx), p.y + static_cast<int>(dy));
        } else if (mode_ == OverlayMode::Selected) {
            if (annotations_.SelectedId() != 0) {
                annotations_.BeginInteractiveEdit(annotations_.SelectedId());
                annotations_.ApplyInteractiveDrag(EditHandle::MoveBody, dx, dy, false);
                annotations_.EndInteractiveEdit(true);
            } else {
                const float w = selectionRect_.right - selectionRect_.left;
                const float h = selectionRect_.bottom - selectionRect_.top;
                const float nl = std::clamp(selectionRect_.left + dx, 0.0f, static_cast<float>(frame_.width) - w);
                const float nt = std::clamp(selectionRect_.top + dy, 0.0f, static_cast<float>(frame_.height) - h);
                selectionRect_ = D2D1::RectF(nl, nt, nl + w, nt + h);
                UpdateToolbarLayout();
            }
            RenderFrame();
        }
    }
}

void CaptureOverlay::ToggleTool(ToolType tool) {
    if (activeTool_ == tool) {
        activeTool_ = ToolType::None;
    } else {
        activeTool_ = tool;
        annotations_.ClearSelection();
        if (tool == ToolType::Mosaic) {
            EnsureMosaicBitmap();
        }
    }
    UpdateToolbarLayout();
    RenderFrame();
}

void CaptureOverlay::ExecuteToolbarAction(ToolbarAction action) {
    switch (action) {
        case ToolbarAction::ToolRect:    ToggleTool(ToolType::Rect); break;
        case ToolbarAction::ToolEllipse: ToggleTool(ToolType::Ellipse); break;
        case ToolbarAction::ToolArrow:   ToggleTool(ToolType::Arrow); break;
        case ToolbarAction::ToolPen:     ToggleTool(ToolType::Pen); break;
        case ToolbarAction::ToolMosaic:  ToggleTool(ToolType::Mosaic); break;
        case ToolbarAction::ToolText:      ToggleTool(ToolType::Text); break;
        case ToolbarAction::ScrollCapture: StartScrollCapture(); break;
        case ToolbarAction::Ocr:           RunOcrOnSelection(); break;
        case ToolbarAction::Undo:
            if (annotations_.Undo()) {
                UpdateToolbarLayout();
                RenderFrame();
            }
            break;
        case ToolbarAction::SaveAs:      CompleteToSaveAs(); break;
        case ToolbarAction::Cancel:      CancelAndClose(); break;
        case ToolbarAction::Done:        CompleteToClipboard(); break;
        default: break;
    }
}

void CaptureOverlay::CompleteToClipboard() {
    CommitTextEdit(true);
    const RECT selPx = GetSelectionPixelRect();
    if (selPx.right <= selPx.left || selPx.bottom <= selPx.top) {
        CancelAndClose();
        return;
    }

    RenderedSelection rendered{};
    if (ImageExporter::RenderSelection(frame_, annotations_.Items(), selPx, rendered)) {
        ImageExporter::CopyToClipboard(hwnd_, rendered);
    }
    CancelAndClose();
}

void CaptureOverlay::CompleteToSaveAs() {
    CommitTextEdit(true);
    const RECT selPx = GetSelectionPixelRect();
    if (selPx.right <= selPx.left || selPx.bottom <= selPx.top) {
        return;
    }

    RenderedSelection rendered{};
    if (!ImageExporter::RenderSelection(frame_, annotations_.Items(), selPx, rendered)) {
        return;
    }

    // Temporarily hide topmost flag so Windows Save File dialog renders cleanly above
    SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    const bool saved = ImageExporter::SaveWithDialog(hwnd_, rendered);
    if (saved) {
        CancelAndClose();
    } else if (hwnd_) {
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetFocus(hwnd_);
        RenderFrame();
    }
}

void CaptureOverlay::StartScrollCapture() {
    CommitTextEdit(true);
    const RECT selPx = GetSelectionPixelRect();
    const int selW = selPx.right - selPx.left;
    const int selH = selPx.bottom - selPx.top;
    if (selW < 32 || selH < 48) {
        ShowToast(L"选区太小，请拉大后再开始截长图");
        return;
    }

    RECT screenRect{
        frame_.originX + selPx.left,
        frame_.originY + selPx.top,
        frame_.originX + selPx.right,
        frame_.originY + selPx.bottom};

    auto scrollCb = std::move(onScrollCapture_);
    onScrollCapture_ = nullptr;
    CancelAndClose();
    if (scrollCb) {
        scrollCb(screenRect);
    }
}

void CaptureOverlay::RunOcrOnSelection() {
    if (ocrBusy_) return;
    CommitTextEdit(true);

    const RECT selPx = GetSelectionPixelRect();
    if (selPx.right <= selPx.left || selPx.bottom <= selPx.top) {
        return;
    }

    RenderedSelection rendered{};
    if (!ImageExporter::RenderSelection(frame_, annotations_.Items(), selPx, rendered)) {
        ShowToast(L"无法准备选区图像进行识别");
        return;
    }

    ocrBusy_ = true;
    ShowToast(L"正在离线识别文字...", 8000);
    RenderFrame();

    HWND targetHwnd = hwnd_;
    std::thread([targetHwnd, img = std::move(rendered)]() {
        auto* payload = new OcrAsyncPayload{};
        std::wstring err;
        payload->success = NativeOcr::RecognizeBgra(img.pixels, img.width, img.height, payload->text, err);
        payload->error = std::move(err);
        if (!PostMessageW(targetHwnd, WM_JUSTSNIP_OCR_DONE, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void CaptureOverlay::BeginTextEdit(D2D1_POINT_2F pt, uint32_t existingAnnotationId) {
    CommitTextEdit(true);

    editingTextAnnotationId_ = existingAnnotationId;
    textEditOrigin_ = pt;
    editingText_.clear();
    imeCompText_.clear();
    textEditColor_ = ColorFromHex(kWeChatPalette[activeColorIndex_].hex);
    textEditSizeTier_ = activeSizeTier_;
    textEditFontSize_ = FontSizeForTier(activeSizeTier_);

    if (existingAnnotationId != 0) {
        if (const Annotation* ann = annotations_.FindById(existingAnnotationId)) {
            editingText_ = ann->text;
            textEditColor_ = ann->color;
            textEditSizeTier_ = ann->sizeTier;
            textEditFontSize_ = ann->fontSize;
            textEditOrigin_ = D2D1::Point2F(ann->bounds.left - 4.0f, ann->bounds.top - 2.0f);
            // Sync toolbar indicators to existing text annotation
            activeSizeTier_ = ann->sizeTier;
            for (int i = 0; i < static_cast<int>(kWeChatPalette.size()); ++i) {
                const D2D1_COLOR_F c = ColorFromHex(kWeChatPalette[i].hex);
                if (std::fabs(c.r - ann->color.r) < 0.02f &&
                    std::fabs(c.g - ann->color.g) < 0.02f &&
                    std::fabs(c.b - ann->color.b) < 0.02f) {
                    activeColorIndex_ = i;
                    break;
                }
            }
        }
    }

    const float x = std::clamp(
        textEditOrigin_.x,
        selectionRect_.left + 2.0f,
        std::max(selectionRect_.left + 2.0f, selectionRect_.right - 48.0f));
    const float y = std::clamp(
        textEditOrigin_.y,
        selectionRect_.top + 2.0f,
        std::max(selectionRect_.top + 2.0f, selectionRect_.bottom - 28.0f));
    textEditOrigin_ = D2D1::Point2F(x, y);

    caretPos_ = editingText_.size();
    isEditingText_ = true;
    caretVisible_ = true;

    if (hwnd_) {
        // Re-enable Windows IME so Chinese Pinyin/Wubi candidate bar follows our caret cleanly
        ImmAssociateContextEx(hwnd_, nullptr, IACE_DEFAULT);
        SetFocus(hwnd_);
        SetTimer(hwnd_, kCaretTimerId, 530, nullptr);
    }

    ComPtr<IDWriteTextLayout> layout;
    BuildActiveTextLayout(layout, textEditBoxRect_, lastCaretPt_, lastCaretHeight_);
    RenderFrame();
    UpdateImeWindowPos();
}

void CaptureOverlay::CommitTextEdit(bool save) {
    if (!isEditingText_) return;

    if (hwnd_) {
        KillTimer(hwnd_, kCaretTimerId);
        if (HIMC himc = ImmGetContext(hwnd_)) {
            ImmNotifyIME(himc, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            ImmReleaseContext(hwnd_, himc);
        }
        ImmAssociateContextEx(hwnd_, nullptr, 0);
    }

    std::wstring finalText = editingText_;
    if (!imeCompText_.empty()) {
        finalText.insert(caretPos_, imeCompText_);
    }

    isEditingText_ = false;
    editingText_.clear();
    imeCompText_.clear();
    caretPos_ = 0;
    textEditBoxRect_ = {};

    if (save) {
        const bool hasContent = finalText.find_first_not_of(L" \t\r\n") != std::wstring::npos;
        const D2D1_POINT_2F committedOrigin{textEditOrigin_.x + 4.0f, textEditOrigin_.y + 2.0f};
        const float maxW = std::max(120.0f, selectionRect_.right - committedOrigin.x - 6.0f);
        if (editingTextAnnotationId_ != 0) {
            if (hasContent) {
                if (const Annotation* existing = annotations_.FindById(editingTextAnnotationId_)) {
                    Annotation updated = *existing;
                    updated.text = finalText;
                    updated.color = textEditColor_;
                    updated.sizeTier = textEditSizeTier_;
                    updated.fontSize = textEditFontSize_;
                    updated.bounds = AnnotationRenderer::MeasureTextBounds(
                        dwriteFactory_.Get(), updated.text, updated.fontSize, committedOrigin, maxW);
                    annotations_.ReplaceAnnotation(updated);
                }
            } else {
                annotations_.Select(editingTextAnnotationId_);
                annotations_.DeleteSelected();
            }
        } else if (hasContent) {
            Annotation item{};
            item.kind = AnnotationKind::Text;
            item.color = textEditColor_;
            item.sizeTier = textEditSizeTier_;
            item.fontSize = textEditFontSize_;
            item.text = finalText;
            item.bounds = AnnotationRenderer::MeasureTextBounds(
                dwriteFactory_.Get(), item.text, item.fontSize, committedOrigin, maxW);
            annotations_.AddAnnotation(std::move(item));
        }
    }

    editingTextAnnotationId_ = 0;
    if (hwnd_ && !closing_) {
        RenderFrame();
    }
}

void CaptureOverlay::ResetCaretBlink() {
    caretVisible_ = true;
    if (hwnd_ && isEditingText_) {
        SetTimer(hwnd_, kCaretTimerId, 530, nullptr);
    }
}

void CaptureOverlay::OnTextKeyDown(WPARAM vk) {
    if (!isEditingText_) return;
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;

    if (vk == VK_ESCAPE || (ctrl && vk == VK_RETURN)) {
        CommitTextEdit(true);
        return;
    }

    if (vk == VK_BACK) {
        if (caretPos_ > 0 && !editingText_.empty()) {
            editingText_.erase(caretPos_ - 1, 1);
            --caretPos_;
            ResetCaretBlink();
            RenderFrame();
            UpdateImeWindowPos();
        }
        return;
    }

    if (vk == VK_DELETE) {
        if (caretPos_ < editingText_.size()) {
            editingText_.erase(caretPos_, 1);
            ResetCaretBlink();
            RenderFrame();
            UpdateImeWindowPos();
        }
        return;
    }

    if (vk == VK_LEFT) {
        if (caretPos_ > 0) {
            --caretPos_;
            ResetCaretBlink();
            RenderFrame();
            UpdateImeWindowPos();
        }
        return;
    }

    if (vk == VK_RIGHT) {
        if (caretPos_ < editingText_.size()) {
            ++caretPos_;
            ResetCaretBlink();
            RenderFrame();
            UpdateImeWindowPos();
        }
        return;
    }

    if (vk == VK_HOME) {
        size_t nl = editingText_.rfind(L'\n', caretPos_ > 0 ? caretPos_ - 1 : 0);
        caretPos_ = (caretPos_ == 0 || nl == std::wstring::npos) ? 0 : (nl + 1);
        ResetCaretBlink();
        RenderFrame();
        UpdateImeWindowPos();
        return;
    }

    if (vk == VK_END) {
        size_t nl = editingText_.find(L'\n', caretPos_);
        caretPos_ = (nl == std::wstring::npos) ? editingText_.size() : nl;
        ResetCaretBlink();
        RenderFrame();
        UpdateImeWindowPos();
        return;
    }

    if (ctrl && vk == 'V') {
        if (OpenClipboard(hwnd_)) {
            if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                if (const wchar_t* raw = static_cast<const wchar_t*>(GlobalLock(hData))) {
                    std::wstring pasted;
                    for (const wchar_t* p = raw; *p; ++p) {
                        if (*p != L'\r') pasted.push_back(*p);
                    }
                    GlobalUnlock(hData);
                    if (!pasted.empty()) {
                        editingText_.insert(caretPos_, pasted);
                        caretPos_ += pasted.size();
                        ResetCaretBlink();
                        RenderFrame();
                        UpdateImeWindowPos();
                    }
                }
            }
            CloseClipboard();
        }
        return;
    }

    if (ctrl && vk == 'C') {
        if (!editingText_.empty() && OpenClipboard(hwnd_)) {
            EmptyClipboard();
            const size_t bytes = (editingText_.size() + 1) * sizeof(wchar_t);
            if (HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
                if (void* dst = GlobalLock(hMem)) {
                    std::memcpy(dst, editingText_.c_str(), bytes);
                    GlobalUnlock(hMem);
                    SetClipboardData(CF_UNICODETEXT, hMem);
                } else {
                    GlobalFree(hMem);
                }
            }
            CloseClipboard();
        }
        return;
    }
}

void CaptureOverlay::OnTextChar(wchar_t ch) {
    if (!isEditingText_) return;

    if (ch == L'\r') {
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            return;
        }
        editingText_.insert(caretPos_, 1, L'\n');
        ++caretPos_;
        ResetCaretBlink();
        RenderFrame();
        UpdateImeWindowPos();
        return;
    }

    if (ch < 0x20 || ch == 0x7F) {
        return;
    }

    editingText_.insert(caretPos_, 1, ch);
    ++caretPos_;
    ResetCaretBlink();
    RenderFrame();
    UpdateImeWindowPos();
}

void CaptureOverlay::OnImeComposition(HWND hwnd, LPARAM lParam) {
    HIMC himc = ImmGetContext(hwnd);
    if (!himc) return;

    if (lParam & GCS_RESULTSTR) {
        const LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, nullptr, 0);
        if (bytes > 0) {
            std::wstring res(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
            ImmGetCompositionStringW(himc, GCS_RESULTSTR, res.data(), static_cast<DWORD>(bytes));
            editingText_.insert(caretPos_, res);
            caretPos_ += res.size();
        }
        imeCompText_.clear();
    }

    if (lParam & GCS_COMPSTR) {
        const LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0);
        if (bytes > 0) {
            imeCompText_.resize(static_cast<size_t>(bytes) / sizeof(wchar_t));
            ImmGetCompositionStringW(himc, GCS_COMPSTR, imeCompText_.data(), static_cast<DWORD>(bytes));
        } else {
            imeCompText_.clear();
        }
    }

    ImmReleaseContext(hwnd, himc);
    ResetCaretBlink();
    RenderFrame();
    UpdateImeWindowPos();
}

bool CaptureOverlay::BuildActiveTextLayout(
    ComPtr<IDWriteTextLayout>& outLayout,
    D2D1_RECT_F& outBoxRect,
    D2D1_POINT_2F& outCaretTop,
    float& outCaretHeight) const {
    outLayout.Reset();
    const float maxW = std::max(100.0f, selectionRect_.right - textEditOrigin_.x - 10.0f);
    const float minW = std::min(maxW, std::max(90.0f, textEditFontSize_ * 4.0f));
    const float minH = textEditFontSize_ * 1.4f;

    outCaretTop = D2D1::Point2F(textEditOrigin_.x + 4.0f, textEditOrigin_.y + 2.0f);
    outCaretHeight = textEditFontSize_ * 1.25f;
    outBoxRect = D2D1::RectF(
        textEditOrigin_.x,
        textEditOrigin_.y,
        textEditOrigin_.x + minW,
        textEditOrigin_.y + minH + 4.0f);

    if (!dwriteFactory_) return false;

    std::wstring display = editingText_;
    if (!imeCompText_.empty()) {
        display.insert(caretPos_, imeCompText_);
    }

    ComPtr<IDWriteTextFormat> fmt;
    if (FAILED(dwriteFactory_->CreateTextFormat(
            L"Microsoft YaHei UI",
            nullptr,
            DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            textEditFontSize_,
            L"zh-CN",
            &fmt))) {
        return false;
    }

    if (FAILED(dwriteFactory_->CreateTextLayout(
            display.c_str(),
            static_cast<UINT32>(display.size()),
            fmt.Get(),
            maxW,
            4000.0f,
            &outLayout))) {
        return false;
    }

    if (!imeCompText_.empty()) {
        DWRITE_TEXT_RANGE compRange{
            static_cast<UINT32>(caretPos_),
            static_cast<UINT32>(imeCompText_.size())};
        outLayout->SetUnderline(TRUE, compRange);
    }

    DWRITE_TEXT_METRICS metrics{};
    if (SUCCEEDED(outLayout->GetMetrics(&metrics))) {
        const float contentW = std::max(minW, metrics.widthIncludingTrailingWhitespace + 18.0f);
        const float contentH = std::max(minH, metrics.height + 6.0f);
        outBoxRect = D2D1::RectF(
            textEditOrigin_.x,
            textEditOrigin_.y,
            textEditOrigin_.x + std::min(maxW + 10.0f, contentW),
            textEditOrigin_.y + contentH);
    }

    const UINT32 caretIdx = static_cast<UINT32>(caretPos_ + imeCompText_.size());
    FLOAT cx = 0.0f;
    FLOAT cy = 0.0f;
    DWRITE_HIT_TEST_METRICS htm{};
    if (SUCCEEDED(outLayout->HitTestTextPosition(caretIdx, FALSE, &cx, &cy, &htm))) {
        outCaretTop = D2D1::Point2F(textEditOrigin_.x + 4.0f + cx, textEditOrigin_.y + 2.0f + cy);
        outCaretHeight = std::max(textEditFontSize_ * 1.15f, htm.height);
    }
    return true;
}

void CaptureOverlay::UpdateImeWindowPos() {
    if (!hwnd_ || !isEditingText_) return;
    HIMC himc = ImmGetContext(hwnd_);
    if (!himc) return;

    const LONG cx = static_cast<LONG>(std::round(lastCaretPt_.x));
    const LONG cy = static_cast<LONG>(std::round(lastCaretPt_.y));
    const LONG ch = static_cast<LONG>(std::round(lastCaretHeight_));

    COMPOSITIONFORM cf{};
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos = POINT{cx, cy};
    ImmSetCompositionWindow(himc, &cf);

    CANDIDATEFORM cand{};
    cand.dwIndex = 0;
    cand.dwStyle = CFS_EXCLUDE;
    cand.ptCurrentPos = POINT{cx, cy + ch + 4};
    cand.rcArea = RECT{cx, cy, cx + 4, cy + ch + 4};
    ImmSetCandidateWindow(himc, &cand);

    ImmReleaseContext(hwnd_, himc);
}

void CaptureOverlay::DrawActiveTextEditor(float uiScale) {
    if (!isEditingText_ || !renderTarget_ || !d2dFactory_) return;

    ComPtr<IDWriteTextLayout> layout;
    if (!BuildActiveTextLayout(layout, textEditBoxRect_, lastCaretPt_, lastCaretHeight_)) {
        return;
    }

    // 100% transparent background (zero white rectangle!) with subtle dashed WeChat-green edit border
    ComPtr<ID2D1SolidColorBrush> greenBrush;
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0x07C160), &greenBrush);

    ComPtr<ID2D1StrokeStyle> dashStyle;
    D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
        D2D1_LINE_JOIN_MITER, 10.0f, D2D1_DASH_STYLE_DASH);
    d2dFactory_->CreateStrokeStyle(&props, nullptr, 0, &dashStyle);

    renderTarget_->DrawRectangle(textEditBoxRect_, greenBrush.Get(), 1.4f * uiScale, dashStyle.Get());

    // Render live text with matching subtle shadow + chosen annotation color directly in Direct2D
    if (layout && (!editingText_.empty() || !imeCompText_.empty())) {
        ComPtr<ID2D1SolidColorBrush> shadowBrush;
        ComPtr<ID2D1SolidColorBrush> textBrush;
        renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.35f), &shadowBrush);
        renderTarget_->CreateSolidColorBrush(textEditColor_, &textBrush);

        const D2D1_POINT_2F textOrigin{textEditOrigin_.x + 4.0f, textEditOrigin_.y + 2.0f};
        renderTarget_->DrawTextLayout(
            D2D1::Point2F(textOrigin.x + 1.0f, textOrigin.y + 1.0f),
            layout.Get(),
            shadowBrush.Get());
        renderTarget_->DrawTextLayout(textOrigin, layout.Get(), textBrush.Get());
    }

    // Crisp blinking caret
    if (caretVisible_) {
        ComPtr<ID2D1SolidColorBrush> caretShadow;
        ComPtr<ID2D1SolidColorBrush> caretBrush;
        renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.45f), &caretShadow);
        renderTarget_->CreateSolidColorBrush(textEditColor_, &caretBrush);

        renderTarget_->DrawLine(
            D2D1::Point2F(lastCaretPt_.x + 1.0f, lastCaretPt_.y + 1.0f),
            D2D1::Point2F(lastCaretPt_.x + 1.0f, lastCaretPt_.y + lastCaretHeight_),
            caretShadow.Get(),
            2.0f * uiScale);
        renderTarget_->DrawLine(
            D2D1::Point2F(lastCaretPt_.x, lastCaretPt_.y + 1.0f),
            D2D1::Point2F(lastCaretPt_.x, lastCaretPt_.y + lastCaretHeight_),
            caretBrush.Get(),
            2.0f * uiScale);
    }
}

void CaptureOverlay::ShowToast(const std::wstring& message, UINT durationMs) {
    toastMessage_ = message;
    toastVisible_ = true;
    if (hwnd_) {
        SetTimer(hwnd_, kToastTimerId, durationMs, nullptr);
        RenderFrame();
    }
}

void CaptureOverlay::CopyHoveredPixelColor() {
    const PixelRgb rgb = frame_.SamplePixel(static_cast<int>(cursorPt_.x), static_cast<int>(cursorPt_.y));
    wchar_t buf[64]{};
    if (showHexColor_) {
        std::swprintf(buf, std::size(buf), L"#%02X%02X%02X", rgb.r, rgb.g, rgb.b);
    } else {
        std::swprintf(buf, std::size(buf), L"RGB(%u, %u, %u)", rgb.r, rgb.g, rgb.b);
    }

    if (OpenClipboard(hwnd_)) {
        EmptyClipboard();
        const size_t bytes = (std::wcslen(buf) + 1) * sizeof(wchar_t);
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (hMem) {
            void* dst = GlobalLock(hMem);
            if (dst) {
                std::memcpy(dst, buf, bytes);
                GlobalUnlock(hMem);
                SetClipboardData(CF_UNICODETEXT, hMem);
            } else {
                GlobalFree(hMem);
            }
        }
        CloseClipboard();
        ShowToast(std::wstring(L"已复制色值 ") + buf, 1400);
    }
}

void CaptureOverlay::DrawSizeBadge(const D2D1_RECT_F& activeRect, float uiScale) {
    if (!dwriteFactory_) return;
    const int w = std::max(0, static_cast<int>(std::round(activeRect.right - activeRect.left)));
    const int h = std::max(0, static_cast<int>(std::round(activeRect.bottom - activeRect.top)));
    if (w == 0 && h == 0) return;

    wchar_t buf[48]{};
    std::swprintf(buf, std::size(buf), L"%d × %d", w, h);

    ComPtr<IDWriteTextFormat> fmt;
    if (FAILED(dwriteFactory_->CreateTextFormat(
            L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 12.0f * uiScale, L"en-US", &fmt))) {
        return;
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwriteFactory_->CreateTextLayout(buf, static_cast<UINT32>(std::wcslen(buf)), fmt.Get(), 220.0f * uiScale, 30.0f * uiScale, &layout))) {
        return;
    }
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);

    const float padX = 8.0f * uiScale;
    const float padY = 4.0f * uiScale;
    const float bw = m.width + padX * 2.0f;
    const float bh = m.height + padY * 2.0f;

    float bx = activeRect.left;
    float by = activeRect.top - bh - 6.0f * uiScale;
    if (by < 4.0f) {
        by = activeRect.top + 6.0f * uiScale;
        bx = activeRect.left + 6.0f * uiScale;
    }

    D2D1_RECT_F badge = D2D1::RectF(bx, by, bx + bw, by + bh);
    ComPtr<ID2D1SolidColorBrush> bgBrush;
    ComPtr<ID2D1SolidColorBrush> textBrush;
    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.11f, 0.12f, 0.14f, 0.88f), &bgBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0xFFFFFF), &textBrush);

    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(badge, 4.0f * uiScale, 4.0f * uiScale), bgBrush.Get());
    renderTarget_->DrawTextLayout(D2D1::Point2F(bx + padX, by + padY), layout.Get(), textBrush.Get());
}

void CaptureOverlay::DrawMagnifier(D2D1_POINT_2F cursorPt, const D2D1_RECT_F& activeRect, float uiScale) {
    if (!desktopBitmap_ || !dwriteFactory_) return;

    const float boxW = 148.0f * uiScale;
    const float zoomH = 104.0f * uiScale;
    const float infoH = 48.0f * uiScale;
    const float totalH = zoomH + infoH;
    const float offset = 20.0f * uiScale;

    const RECT mon = frame_.FindMonitorRectAt(static_cast<int>(cursorPt.x), static_cast<int>(cursorPt.y));
    float mx = cursorPt.x + offset;
    float my = cursorPt.y + offset;
    if (mx + boxW > mon.right - 8.0f) mx = cursorPt.x - offset - boxW;
    if (my + totalH > mon.bottom - 8.0f) my = cursorPt.y - offset - totalH;
    mx = std::clamp(mx, static_cast<float>(mon.left) + 4.0f, static_cast<float>(mon.right) - boxW - 4.0f);
    my = std::clamp(my, static_cast<float>(mon.top) + 4.0f, static_cast<float>(mon.bottom) - totalH - 4.0f);

    const D2D1_RECT_F cardRect = D2D1::RectF(mx, my, mx + boxW, my + totalH);
    const D2D1_RECT_F zoomRect = D2D1::RectF(mx + 1.0f, my + 1.0f, mx + boxW - 1.0f, my + zoomH);

    // 15x11 physical pixel window centered around cursor
    const int halfCols = 7;
    const int halfRows = 5;
    const float px = std::floor(cursorPt.x);
    const float py = std::floor(cursorPt.y);
    const D2D1_RECT_F srcRect = D2D1::RectF(
        std::clamp(px - halfCols, 0.0f, static_cast<float>(frame_.width - 1)),
        std::clamp(py - halfRows, 0.0f, static_cast<float>(frame_.height - 1)),
        std::clamp(px + halfCols + 1.0f, 1.0f, static_cast<float>(frame_.width)),
        std::clamp(py + halfRows + 1.0f, 1.0f, static_cast<float>(frame_.height)));

    ComPtr<ID2D1SolidColorBrush> bgBrush;
    ComPtr<ID2D1SolidColorBrush> borderBrush;
    ComPtr<ID2D1SolidColorBrush> greenBrush;
    ComPtr<ID2D1SolidColorBrush> whiteBrush;
    ComPtr<ID2D1SolidColorBrush> subTextBrush;

    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.11f, 0.12f, 0.14f, 0.94f), &bgBrush);
    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.25f), &borderBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0x07C160), &greenBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0xFFFFFF), &whiteBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0x9BA1AB), &subTextBrush);

    renderTarget_->FillRectangle(cardRect, bgBrush.Get());
    renderTarget_->DrawBitmap(
        desktopBitmap_.Get(),
        zoomRect,
        1.0f,
        D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
        srcRect);

    // Crosshair centered in zoom view
    const float zcx = (zoomRect.left + zoomRect.right) * 0.5f;
    const float zcy = (zoomRect.top + zoomRect.bottom) * 0.5f;
    const float cellW = (zoomRect.right - zoomRect.left) / (halfCols * 2 + 1);
    const float cellH = (zoomRect.bottom - zoomRect.top) / (halfRows * 2 + 1);

    ComPtr<ID2D1SolidColorBrush> crossBrush;
    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.03f, 0.76f, 0.38f, 0.75f), &crossBrush);
    renderTarget_->DrawLine(D2D1::Point2F(zoomRect.left, zcy), D2D1::Point2F(zoomRect.right, zcy), crossBrush.Get(), 1.2f * uiScale);
    renderTarget_->DrawLine(D2D1::Point2F(zcx, zoomRect.top), D2D1::Point2F(zcx, zoomRect.bottom), crossBrush.Get(), 1.2f * uiScale);
    renderTarget_->DrawRectangle(
        D2D1::RectF(zcx - cellW * 0.5f, zcy - cellH * 0.5f, zcx + cellW * 0.5f, zcy + cellH * 0.5f),
        whiteBrush.Get(),
        1.2f * uiScale);

    // Pixel color & coordinates info
    const PixelRgb rgb = frame_.SamplePixel(static_cast<int>(px), static_cast<int>(py));
    const int selW = std::max(0, static_cast<int>(std::round(activeRect.right - activeRect.left)));
    const int selH = std::max(0, static_cast<int>(std::round(activeRect.bottom - activeRect.top)));

    wchar_t line1[64]{};
    std::swprintf(line1, std::size(line1), L"%d × %d  (%d,%d)", selW, selH, static_cast<int>(px), static_cast<int>(py));

    wchar_t line2[64]{};
    if (showHexColor_) {
        std::swprintf(line2, std::size(line2), L"#%02X%02X%02X  C复制", rgb.r, rgb.g, rgb.b);
    } else {
        std::swprintf(line2, std::size(line2), L"%u,%u,%u  C复制", rgb.r, rgb.g, rgb.b);
    }

    ComPtr<IDWriteTextFormat> fmt;
    if (SUCCEEDED(dwriteFactory_->CreateTextFormat(
            L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 10.5f * uiScale, L"zh-CN", &fmt))) {
        const float tx = mx + 8.0f * uiScale;
        const float ty1 = my + zoomH + 6.0f * uiScale;
        const float ty2 = ty1 + 18.0f * uiScale;

        renderTarget_->DrawTextW(
            line1, static_cast<UINT32>(std::wcslen(line1)), fmt.Get(),
            D2D1::RectF(tx, ty1, mx + boxW - 6.0f, ty1 + 18.0f * uiScale), subTextBrush.Get());

        // Color swatch preview
        ComPtr<ID2D1SolidColorBrush> swatchBrush;
        renderTarget_->CreateSolidColorBrush(
            D2D1::ColorF(rgb.r / 255.0f, rgb.g / 255.0f, rgb.b / 255.0f, 1.0f), &swatchBrush);
        D2D1_RECT_F sw = D2D1::RectF(tx, ty2 + 1.5f * uiScale, tx + 11.0f * uiScale, ty2 + 12.5f * uiScale);
        renderTarget_->FillRectangle(sw, swatchBrush.Get());
        renderTarget_->DrawRectangle(sw, whiteBrush.Get(), 0.8f);

        renderTarget_->DrawTextW(
            line2, static_cast<UINT32>(std::wcslen(line2)), fmt.Get(),
            D2D1::RectF(tx + 15.0f * uiScale, ty2, mx + boxW - 4.0f, ty2 + 18.0f * uiScale), whiteBrush.Get());
    }

    renderTarget_->DrawRectangle(cardRect, borderBrush.Get(), 1.2f);
}

void CaptureOverlay::DrawToast(float uiScale) {
    if (!toastVisible_ || toastMessage_.empty() || !dwriteFactory_) return;

    ComPtr<IDWriteTextFormat> fmt;
    if (FAILED(dwriteFactory_->CreateTextFormat(
            L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 13.0f * uiScale, L"zh-CN", &fmt))) {
        return;
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwriteFactory_->CreateTextLayout(
            toastMessage_.c_str(), static_cast<UINT32>(toastMessage_.size()),
            fmt.Get(), 400.0f * uiScale, 40.0f * uiScale, &layout))) {
        return;
    }
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);

    const RECT mon = frame_.FindMonitorRectAt(static_cast<int>(cursorPt_.x), static_cast<int>(cursorPt_.y));
    const float pw = m.width + 26.0f * uiScale;
    const float ph = m.height + 14.0f * uiScale;
    const float px = (mon.left + mon.right - pw) * 0.5f;
    const float py = mon.top + 36.0f * uiScale;
    const D2D1_RECT_F pill = D2D1::RectF(px, py, px + pw, py + ph);

    ComPtr<ID2D1SolidColorBrush> bgBrush;
    ComPtr<ID2D1SolidColorBrush> borderBrush;
    ComPtr<ID2D1SolidColorBrush> textBrush;
    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.12f, 0.14f, 0.16f, 0.94f), &bgBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0x07C160), &borderBrush);
    renderTarget_->CreateSolidColorBrush(ColorFromHex(0xFFFFFF), &textBrush);

    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(pill, ph * 0.5f, ph * 0.5f), bgBrush.Get());
    renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(pill, ph * 0.5f, ph * 0.5f), borderBrush.Get(), 1.2f);
    renderTarget_->DrawTextLayout(D2D1::Point2F(px + 13.0f * uiScale, py + 7.0f * uiScale), layout.Get(), textBrush.Get());
}

void CaptureOverlay::RenderFrame() {
    if (!renderTarget_ || !desktopBitmap_) return;

    renderTarget_->BeginDraw();

    const D2D1_RECT_F fullRect = D2D1::RectF(
        0.0f, 0.0f, static_cast<float>(frame_.width), static_cast<float>(frame_.height));

    // 1. Frozen desktop background at 1:1 native physical resolution
    renderTarget_->DrawBitmap(desktopBitmap_.Get(), fullRect);

    // Determine active highlight rect
    const bool isHoverPhase = (mode_ == OverlayMode::HoveringWindow || mode_ == OverlayMode::PendingClickOrDrag);
    const D2D1_RECT_F activeRect = isHoverPhase ? hoveredWindowRect_ : selectionRect_;
    const float uiScale = GetUiScaleAt(cursorPt_);

    // 2. Dark translucent mask OUTSIDE activeRect (4 strips -> 100% lossless brightness inside selection!)
    ComPtr<ID2D1SolidColorBrush> maskBrush;
    renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.44f), &maskBrush);
    if (activeRect.right > activeRect.left && activeRect.bottom > activeRect.top) {
        renderTarget_->FillRectangle(D2D1::RectF(0.0f, 0.0f, fullRect.right, activeRect.top), maskBrush.Get());
        renderTarget_->FillRectangle(D2D1::RectF(0.0f, activeRect.bottom, fullRect.right, fullRect.bottom), maskBrush.Get());
        renderTarget_->FillRectangle(D2D1::RectF(0.0f, activeRect.top, activeRect.left, activeRect.bottom), maskBrush.Get());
        renderTarget_->FillRectangle(D2D1::RectF(activeRect.right, activeRect.top, fullRect.right, activeRect.bottom), maskBrush.Get());
    } else {
        renderTarget_->FillRectangle(fullRect, maskBrush.Get());
    }

    // 3. Vector annotations clipped inside selectionRect
    if (!isHoverPhase && selectionRect_.right > selectionRect_.left && selectionRect_.bottom > selectionRect_.top) {
        renderTarget_->PushAxisAlignedClip(selectionRect_, D2D1_ANTIALIAS_MODE_ALIASED);

        // Hide currently inline-edited text annotation to prevent double-rendering behind EDIT control
        if (editingTextAnnotationId_ != 0) {
            std::vector<Annotation> filtered;
            filtered.reserve(annotations_.Items().size());
            for (const auto& it : annotations_.Items()) {
                if (it.id != editingTextAnnotationId_) {
                    filtered.push_back(it);
                }
            }
            AnnotationRenderer::DrawAnnotations(
                renderTarget_.Get(), d2dFactory_.Get(), dwriteFactory_.Get(),
                mosaicBrush_.Get(), filtered, hasDraftAnnotation_ ? &draftAnnotation_ : nullptr);
        } else {
            AnnotationRenderer::DrawAnnotations(
                renderTarget_.Get(), d2dFactory_.Get(), dwriteFactory_.Get(),
                mosaicBrush_.Get(), annotations_.Items(), hasDraftAnnotation_ ? &draftAnnotation_ : nullptr);
        }

        // Secondary editing selection handles
        if (const Annotation* selAnn = annotations_.GetSelected()) {
            AnnotationRenderer::DrawSelectionHandles(renderTarget_.Get(), d2dFactory_.Get(), *selAnn, uiScale);
        }

        // Pure Direct2D transparent inline text editor (never white-boxed, never overwritten!)
        if (isEditingText_) {
            DrawActiveTextEditor(uiScale);
        }

        renderTarget_->PopAxisAlignedClip();
    }

    // 4. Selection / Hovered Window border + 8 resize handles
    if (activeRect.right > activeRect.left && activeRect.bottom > activeRect.top) {
        ComPtr<ID2D1SolidColorBrush> greenBrush;
        ComPtr<ID2D1SolidColorBrush> whiteBrush;
        renderTarget_->CreateSolidColorBrush(ColorFromHex(0x07C160), &greenBrush);
        renderTarget_->CreateSolidColorBrush(ColorFromHex(0xFFFFFF), &whiteBrush);

        const float borderW = (isHoverPhase ? 3.0f : 1.8f) * uiScale;
        renderTarget_->DrawRectangle(activeRect, greenBrush.Get(), borderW);

        if (!isHoverPhase && mode_ != OverlayMode::CreatingSelection) {
            const float hr = 3.6f * uiScale;
            for (const auto& hp : AnnotationManager::GetRectHandles(activeRect)) {
                D2D1_RECT_F hBox = D2D1::RectF(hp.x - hr, hp.y - hr, hp.x + hr, hp.y + hr);
                renderTarget_->FillRectangle(hBox, greenBrush.Get());
                renderTarget_->DrawRectangle(hBox, whiteBrush.Get(), 1.2f);
            }
        }

        DrawSizeBadge(activeRect, uiScale);
    }

    // 5. Magnifier Loupe during hover / creation / resizing
    if (isHoverPhase || mode_ == OverlayMode::CreatingSelection || mode_ == OverlayMode::ResizingSelection) {
        DrawMagnifier(cursorPt_, activeRect, uiScale);
    }

    // 6. Floating WeChat-style Toolbar
    if (!isHoverPhase && mode_ != OverlayMode::CreatingSelection) {
        const D2D1_POINT_2F anchor{
            (selectionRect_.left + selectionRect_.right) * 0.5f,
            (selectionRect_.top + selectionRect_.bottom) * 0.5f};
        toolbar_.Render(
            renderTarget_.Get(),
            d2dFactory_.Get(),
            dwriteFactory_.Get(),
            activeTool_,
            activeSizeTier_,
            activeColorIndex_,
            annotations_.CanUndo(),
            ocrBusy_,
            GetUiScaleAt(anchor));
    }

    // 7. Toast banner
    DrawToast(uiScale);

    const HRESULT hr = renderTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        ReleaseDirect2DResources();
        CreateDirect2DResources();
    }
}

} // namespace justsnip

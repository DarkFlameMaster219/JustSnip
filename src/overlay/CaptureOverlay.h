#pragma once

#include "annotation/AnnotationManager.h"
#include "capture/ScreenCapture.h"
#include "capture/WindowDetector.h"
#include "overlay/ToolbarView.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <functional>
#include <string>

namespace justsnip {

class CaptureOverlay {
public:
    using OnClosedCallback = std::function<void()>;
    using OnScrollCaptureCallback = std::function<void(const RECT& captureScreenRect)>;

    CaptureOverlay();
    ~CaptureOverlay();

    // Captures the virtual desktop & window snapshot first, then displays the full-screen overlay.
    bool StartCapture(
        HINSTANCE hInstance,
        HWND ownerWindow,
        OnClosedCallback onClosed,
        OnScrollCaptureCallback onScrollCapture = nullptr);
    void CancelAndClose();
    bool IsActive() const { return hwnd_ != nullptr; }

private:
    enum class OverlayMode {
        HoveringWindow,
        PendingClickOrDrag,
        CreatingSelection,
        Selected,
        MovingSelection,
        ResizingSelection,
        DrawingAnnotation,
        EditingAnnotation
    };

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool CreateDirect2DResources();
    void ReleaseDirect2DResources();
    void EnsureMosaicBitmap();

    void RenderFrame();
    void DrawActiveTextEditor(float uiScale);
    void DrawMagnifier(D2D1_POINT_2F cursorPt, const D2D1_RECT_F& activeRect, float uiScale);
    void DrawSizeBadge(const D2D1_RECT_F& activeRect, float uiScale);
    void DrawToast(float uiScale);

    float GetUiScaleAt(D2D1_POINT_2F pt) const;
    void UpdateToolbarLayout();
    void UpdateCursor(D2D1_POINT_2F pt);

    // Selection helpers
    EditHandle HitTestSelectionHandles(D2D1_POINT_2F pt, float uiScale) const;
    D2D1_RECT_F ClampSelectionToScreen(D2D1_RECT_F r) const;
    RECT GetSelectionPixelRect() const;

    // Input handlers
    void OnLButtonDown(D2D1_POINT_2F pt);
    void OnMouseMove(D2D1_POINT_2F pt);
    void OnLButtonUp(D2D1_POINT_2F pt);
    void OnLButtonDblClk(D2D1_POINT_2F pt);
    void OnRButtonUp(D2D1_POINT_2F pt);
    void OnKeyDown(WPARAM vk);

    // Toolbar actions
    void ExecuteToolbarAction(ToolbarAction action);
    void ToggleTool(ToolType tool);
    void CompleteToClipboard();
    void CompleteToSaveAs();
    void StartScrollCapture();
    void RunOcrOnSelection();

    // Pure Direct2D/DirectWrite transparent inline text editing + native IME
    void BeginTextEdit(D2D1_POINT_2F pt, uint32_t existingAnnotationId = 0);
    void CommitTextEdit(bool save);
    void OnTextKeyDown(WPARAM vk);
    void OnTextChar(wchar_t ch);
    void OnImeComposition(HWND hwnd, LPARAM lParam);
    void UpdateImeWindowPos();
    void ResetCaretBlink();
    bool BuildActiveTextLayout(
        Microsoft::WRL::ComPtr<IDWriteTextLayout>& outLayout,
        D2D1_RECT_F& outBoxRect,
        D2D1_POINT_2F& outCaretTop,
        float& outCaretHeight) const;

    void ShowToast(const std::wstring& message, UINT durationMs = 1500);
    void CopyHoveredPixelColor();

    HINSTANCE hInstance_ = nullptr;
    HWND ownerWindow_ = nullptr;
    HWND hwnd_ = nullptr;
    OnClosedCallback onClosed_;
    OnScrollCaptureCallback onScrollCapture_;

    CapturedFrame frame_;
    WindowDetector windowDetector_;
    AnnotationManager annotations_;
    ToolbarView toolbar_;

    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> renderTarget_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> desktopBitmap_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> mosaicBitmap_;
    Microsoft::WRL::ComPtr<ID2D1BitmapBrush> mosaicBrush_;

    OverlayMode mode_ = OverlayMode::HoveringWindow;
    bool preferChildWindow_ = true;
    bool showHexColor_ = true;

    D2D1_POINT_2F cursorPt_{};
    D2D1_POINT_2F dragStartPt_{};
    D2D1_RECT_F hoveredWindowRect_{};
    D2D1_RECT_F selectionRect_{};
    D2D1_RECT_F dragInitialSelection_{};
    EditHandle activeDragHandle_ = EditHandle::None;

    ToolType activeTool_ = ToolType::None;
    int activeSizeTier_ = 1;
    int activeColorIndex_ = 0; // WeChat red default

    bool hasDraftAnnotation_ = false;
    Annotation draftAnnotation_{};

    // Pure Direct2D transparent inline text editing state (zero GDI/D2D flicker or white box)
    bool isEditingText_ = false;
    std::wstring editingText_;
    std::wstring imeCompText_;
    size_t caretPos_ = 0;
    bool caretVisible_ = true;
    D2D1_POINT_2F textEditOrigin_{};
    D2D1_RECT_F textEditBoxRect_{};
    D2D1_POINT_2F lastCaretPt_{};
    float lastCaretHeight_ = 24.0f;
    D2D1_COLOR_F textEditColor_ = ColorFromHex(0xFA5151);
    int textEditSizeTier_ = 1;
    float textEditFontSize_ = 24.0f;
    uint32_t editingTextAnnotationId_ = 0;

    // Toast notification state
    std::wstring toastMessage_;
    bool toastVisible_ = false;

    // Async OCR state
    bool ocrBusy_ = false;
    bool closing_ = false;
};

} // namespace justsnip

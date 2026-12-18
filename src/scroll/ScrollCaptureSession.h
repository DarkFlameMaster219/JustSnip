#pragma once

#include "scroll/ImageStitcher.h"

#include <d2d1.h>
#include <dwrite.h>
#include <windows.h>
#include <wrl/client.h>
#include <functional>
#include <string>
#include <vector>

namespace justsnip {

class ScrollCaptureSession {
public:
    using OnClosedCallback = std::function<void()>;

    ScrollCaptureSession();
    ~ScrollCaptureSession();

    // Starts a live scrolling screenshot session on the given physical screen rectangle.
    bool Start(HINSTANCE hInstance, HWND ownerWindow, const RECT& captureScreenRect, OnClosedCallback onClosed);
    void CancelAndClose();
    bool IsActive() const { return panelHwnd_ != nullptr; }

private:
    enum class PanelButton {
        None = 0,
        ToggleAuto,
        SaveAs,
        Cancel,
        Done
    };

    static LRESULT CALLBACK FrameWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK PanelWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);

    LRESULT HandlePanelMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool CreateFrameWindow();
    bool CreatePanelWindow();
    bool CreatePanelD2DResources();
    void ReleasePanelD2DResources();
    void UpdateFrameBorderVisual();
    void UpdatePreviewBitmap();
    void RenderPanel();

    bool CaptureRegionBgra(std::vector<uint8_t>& outBgra) const;
    void OnCaptureTick();
    void SendAutoScrollWheel();
    void PlaceCursorInsideCapture();

    PanelButton HitTestPanelButton(D2D1_POINT_2F pt) const;
    void LayoutPanelRects();
    void FinishToClipboard();
    void FinishToSaveAs();
    void ToggleAutoScroll();

    HINSTANCE hInstance_ = nullptr;
    HWND ownerWindow_ = nullptr;
    HWND frameHwnd_ = nullptr;
    HWND panelHwnd_ = nullptr;
    OnClosedCallback onClosed_;

    RECT captureRect_{};
    int panelW_ = 256;
    int panelH_ = 470;
    float uiScale_ = 1.0f;

    ImageStitcher stitcher_;
    std::vector<uint8_t> captureScratch_;

    // Direct2D resources for live preview & control panel
    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> renderTarget_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> previewBitmap_;
    int previewBmpW_ = 0;
    int previewBmpH_ = 0;

    // Panel layout rects
    D2D1_RECT_F headerRect_{};
    D2D1_RECT_F previewRect_{};
    D2D1_RECT_F btnAutoRect_{};
    D2D1_RECT_F btnSaveRect_{};
    D2D1_RECT_F btnCancelRect_{};
    D2D1_RECT_F btnDoneRect_{};
    PanelButton hoveredBtn_ = PanelButton::None;

    // Dragging panel header
    bool draggingPanel_ = false;
    POINT dragStartCursor_{};
    POINT dragStartWinPos_{};

    // Scrolling state (default manual scroll; opt-in auto scroll via panel button)
    bool autoScroll_ = false;
    bool cursorPlacedOnce_ = false;
    bool waitingForSettle_ = false;
    int wheelNotches_ = 3;
    int noChangeStreak_ = 0;
    bool warningState_ = false;
    std::wstring statusText_ = L"请滚动鼠标滚轮进行拼接";
    HHOOK kbHook_ = nullptr;
    bool inModalDialog_ = false;
    bool closing_ = false;
};

} // namespace justsnip

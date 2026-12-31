#pragma once

#include "annotation/AnnotationTypes.h"
#include <d2d1.h>
#include <dwrite.h>
#include <string>
#include <vector>

namespace justsnip {

enum class ToolbarAction {
    None = 0,
    ToolRect,
    ToolEllipse,
    ToolArrow,
    ToolPen,
    ToolMosaic,
    ToolText,
    ScrollCapture,
    Ocr,
    QrScan,
    Undo,
    SaveAs,
    Cancel,
    Done
};

struct ToolbarHit {
    ToolbarAction action = ToolbarAction::None;
    int sizeTier = -1;    // 0, 1, 2 if a size dot was hit
    int colorIndex = -1;  // 0..7 if a color swatch was hit

    bool AnyHit() const {
        return action != ToolbarAction::None || sizeTier >= 0 || colorIndex >= 0;
    }
};

class ToolbarView {
public:
    void Layout(
        const D2D1_RECT_F& selectionRect,
        const RECT& monitorBounds,
        float uiScale,
        bool showSubBar,
        bool showColorPalette);

    bool HitTestBounds(D2D1_POINT_2F pt) const;
    ToolbarHit HitTest(D2D1_POINT_2F pt) const;

    void UpdateHover(D2D1_POINT_2F pt);

    void Render(
        ID2D1RenderTarget* rt,
        ID2D1Factory* d2dFactory,
        IDWriteFactory* dwriteFactory,
        ToolType activeTool,
        int activeSizeTier,
        int activeColorIndex,
        bool canUndo,
        bool ocrBusy,
        bool qrBusy,
        float uiScale) const;

    D2D1_RECT_F MainBarRect() const { return mainBarRect_; }
    D2D1_RECT_F SubBarRect() const { return subBarRect_; }
    bool IsSubBarVisible() const { return subBarVisible_; }

private:
    struct ButtonSlot {
        ToolbarAction action;
        D2D1_RECT_F rect;
        const wchar_t* tooltip;
    };

    struct SwatchSlot {
        int index;
        D2D1_RECT_F rect;
    };

    D2D1_RECT_F mainBarRect_{};
    D2D1_RECT_F subBarRect_{};
    bool subBarVisible_ = false;
    bool subBarShowsColors_ = true;
    bool subBarAboveMain_ = false;

    std::vector<ButtonSlot> buttons_;
    std::vector<float> separatorsX_;
    std::vector<SwatchSlot> sizeDots_;
    std::vector<SwatchSlot> colorSwatches_;
    float subBarSeparatorX_ = 0.0f;

    ToolbarAction hoveredAction_ = ToolbarAction::None;
    int hoveredSizeTier_ = -1;
    int hoveredColorIndex_ = -1;
};

} // namespace justsnip

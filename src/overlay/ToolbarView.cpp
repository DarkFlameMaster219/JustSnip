#include "overlay/ToolbarView.h"
#include "annotation/AnnotationRenderer.h"

#include <wrl/client.h>
#include <algorithm>
#include <cmath>

namespace justsnip {

using Microsoft::WRL::ComPtr;

namespace {

bool PtInRectF(const D2D1_RECT_F& r, D2D1_POINT_2F p) {
    return p.x >= r.left && p.x <= r.right && p.y >= r.top && p.y <= r.bottom;
}

void DrawButtonIcon(
    ID2D1RenderTarget* rt,
    ID2D1Factory* factory,
    IDWriteFactory* dwrite,
    ToolbarAction action,
    const D2D1_RECT_F& r,
    D2D1_COLOR_F color,
    float s) {
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(rt->CreateSolidColorBrush(color, &brush))) return;

    const float cx = (r.left + r.right) * 0.5f;
    const float cy = (r.top + r.bottom) * 0.5f;
    const float stroke = 1.8f * s;

    switch (action) {
        case ToolbarAction::ToolRect: {
            const float hw = 7.0f * s;
            const float hh = 5.5f * s;
            rt->DrawRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(cx - hw, cy - hh, cx + hw, cy + hh), 1.5f * s, 1.5f * s),
                brush.Get(),
                stroke);
            break;
        }
        case ToolbarAction::ToolEllipse: {
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 6.8f * s, 5.8f * s), brush.Get(), stroke);
            break;
        }
        case ToolbarAction::ToolArrow: {
            ComPtr<ID2D1PathGeometry> geo;
            if (AnnotationRenderer::BuildWeChatArrowGeometry(
                    factory,
                    D2D1::Point2F(cx - 6.5f * s, cy + 5.5f * s),
                    D2D1::Point2F(cx + 6.5f * s, cy - 5.5f * s),
                    2.2f * s,
                    &geo)) {
                rt->FillGeometry(geo.Get(), brush.Get());
            }
            break;
        }
        case ToolbarAction::ToolPen: {
            ComPtr<ID2D1PathGeometry> geo;
            if (SUCCEEDED(factory->CreatePathGeometry(&geo))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(geo->Open(&sink))) {
                    sink->BeginFigure(D2D1::Point2F(cx - 6.8f * s, cy + 4.0f * s), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddBezier(D2D1::BezierSegment(
                        D2D1::Point2F(cx - 3.0f * s, cy - 7.5f * s),
                        D2D1::Point2F(cx + 1.5f * s, cy + 7.5f * s),
                        D2D1::Point2F(cx + 6.8f * s, cy - 3.5f * s)));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    if (SUCCEEDED(sink->Close())) {
                        ComPtr<ID2D1StrokeStyle> style;
                        D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
                            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
                        factory->CreateStrokeStyle(&props, nullptr, 0, &style);
                        rt->DrawGeometry(geo.Get(), brush.Get(), 2.0f * s, style.Get());
                    }
                }
            }
            break;
        }
        case ToolbarAction::ToolMosaic: {
            const float cell = 4.2f * s;
            const float x0 = cx - cell * 1.5f;
            const float y0 = cy - cell * 1.5f;
            ComPtr<ID2D1SolidColorBrush> dimBrush;
            D2D1_COLOR_F dimC = color;
            dimC.a *= 0.42f;
            rt->CreateSolidColorBrush(dimC, &dimBrush);
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 3; ++col) {
                    D2D1_RECT_F sq = D2D1::RectF(
                        x0 + col * cell + 0.4f,
                        y0 + row * cell + 0.4f,
                        x0 + (col + 1) * cell - 0.4f,
                        y0 + (row + 1) * cell - 0.4f);
                    rt->FillRectangle(sq, ((row + col) % 2 == 0) ? brush.Get() : dimBrush.Get());
                }
            }
            break;
        }
        case ToolbarAction::ToolText: {
            if (!dwrite) break;
            ComPtr<IDWriteTextFormat> fmt;
            if (SUCCEEDED(dwrite->CreateTextFormat(
                    L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL, 15.0f * s, L"en-US", &fmt))) {
                fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                rt->DrawTextW(L"A", 1, fmt.Get(), r, brush.Get());
            }
            break;
        }
        case ToolbarAction::ScrollCapture: {
            // Sleek long-page frame with downward scroll arrow
            ComPtr<ID2D1StrokeStyle> style;
            D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
                D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
            factory->CreateStrokeStyle(&props, nullptr, 0, &style);
            // Outer tall scroll bars on left & right
            const float hw = 6.2f * s;
            const float hh = 6.8f * s;
            rt->DrawLine(D2D1::Point2F(cx - hw, cy - hh), D2D1::Point2F(cx - hw, cy + hh), brush.Get(), 1.6f * s, style.Get());
            rt->DrawLine(D2D1::Point2F(cx + hw, cy - hh), D2D1::Point2F(cx + hw, cy + hh), brush.Get(), 1.6f * s, style.Get());
            // Center vertical arrow pointing downward
            rt->DrawLine(D2D1::Point2F(cx, cy - 5.8f * s), D2D1::Point2F(cx, cy + 5.2f * s), brush.Get(), stroke, style.Get());
            rt->DrawLine(D2D1::Point2F(cx - 3.3f * s, cy + 2.0f * s), D2D1::Point2F(cx, cy + 5.6f * s), brush.Get(), stroke, style.Get());
            rt->DrawLine(D2D1::Point2F(cx + 3.3f * s, cy + 2.0f * s), D2D1::Point2F(cx, cy + 5.6f * s), brush.Get(), stroke, style.Get());
            // Small upper chevron indicating continuous scroll
            rt->DrawLine(D2D1::Point2F(cx - 2.6f * s, cy - 3.2f * s), D2D1::Point2F(cx, cy - 0.8f * s), brush.Get(), 1.4f * s, style.Get());
            rt->DrawLine(D2D1::Point2F(cx + 2.6f * s, cy - 3.2f * s), D2D1::Point2F(cx, cy - 0.8f * s), brush.Get(), 1.4f * s, style.Get());
            break;
        }
        case ToolbarAction::Ocr: {
            // Corner brackets + horizontal scan bar
            const float h = 6.8f * s;
            const float leg = 3.6f * s;
            // Top-left
            rt->DrawLine(D2D1::Point2F(cx - h, cy - h + leg), D2D1::Point2F(cx - h, cy - h), brush.Get(), stroke);
            rt->DrawLine(D2D1::Point2F(cx - h, cy - h), D2D1::Point2F(cx - h + leg, cy - h), brush.Get(), stroke);
            // Top-right
            rt->DrawLine(D2D1::Point2F(cx + h - leg, cy - h), D2D1::Point2F(cx + h, cy - h), brush.Get(), stroke);
            rt->DrawLine(D2D1::Point2F(cx + h, cy - h), D2D1::Point2F(cx + h, cy - h + leg), brush.Get(), stroke);
            // Bottom-left
            rt->DrawLine(D2D1::Point2F(cx - h, cy + h - leg), D2D1::Point2F(cx - h, cy + h), brush.Get(), stroke);
            rt->DrawLine(D2D1::Point2F(cx - h, cy + h), D2D1::Point2F(cx - h + leg, cy + h), brush.Get(), stroke);
            // Bottom-right
            rt->DrawLine(D2D1::Point2F(cx + h - leg, cy + h), D2D1::Point2F(cx + h, cy + h), brush.Get(), stroke);
            rt->DrawLine(D2D1::Point2F(cx + h, cy + h), D2D1::Point2F(cx + h, cy + h - leg), brush.Get(), stroke);
            // Text lines inside
            rt->DrawLine(D2D1::Point2F(cx - 4.0f * s, cy - 2.0f * s), D2D1::Point2F(cx + 4.0f * s, cy - 2.0f * s), brush.Get(), 1.5f * s);
            rt->DrawLine(D2D1::Point2F(cx - 4.0f * s, cy + 2.0f * s), D2D1::Point2F(cx + 2.5f * s, cy + 2.0f * s), brush.Get(), 1.5f * s);
            break;
        }
        case ToolbarAction::QrScan: {
            // Crisp minimalist QR code icon: 3 finder squares + inner dots + data modules
            const float f = 5.4f * s;
            const float gap = 1.4f * s;
            const float tlX = cx - f - gap * 0.5f;
            const float tlY = cy - f - gap * 0.5f;
            const float trX = cx + gap * 0.5f;
            const float trY = tlY;
            const float blX = tlX;
            const float blY = cy + gap * 0.5f;
            const float qStroke = 1.35f * s;
            const float dot = 2.0f * s;

            auto drawFinder = [&](float x, float y) {
                rt->DrawRectangle(D2D1::RectF(x, y, x + f, y + f), brush.Get(), qStroke);
                const float dx = x + (f - dot) * 0.5f;
                const float dy = y + (f - dot) * 0.5f;
                rt->FillRectangle(D2D1::RectF(dx, dy, dx + dot, dy + dot), brush.Get());
            };
            drawFinder(tlX, tlY);
            drawFinder(trX, trY);
            drawFinder(blX, blY);

            // Bottom-right data modules (2x2 pattern with top-right & bottom-left dark + corner)
            const float brX = trX;
            const float brY = blY;
            const float cell = 2.1f * s;
            rt->FillRectangle(D2D1::RectF(brX, brY, brX + cell, brY + cell), brush.Get());
            rt->FillRectangle(D2D1::RectF(brX + f - cell, brY + f - cell, brX + f, brY + f), brush.Get());
            rt->FillRectangle(D2D1::RectF(brX + f - cell, brY, brX + f, brY + cell), brush.Get());
            break;
        }
        case ToolbarAction::Undo: {
            ComPtr<ID2D1PathGeometry> geo;
            if (SUCCEEDED(factory->CreatePathGeometry(&geo))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(geo->Open(&sink))) {
                    // Curved arrow back-left
                    sink->BeginFigure(D2D1::Point2F(cx - 5.5f * s, cy - 1.5f * s), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx + 2.0f * s, cy - 1.5f * s));
                    sink->AddArc(D2D1::ArcSegment(
                        D2D1::Point2F(cx + 2.0f * s, cy + 5.5f * s),
                        D2D1::SizeF(3.5f * s, 3.5f * s),
                        0.0f,
                        D2D1_SWEEP_DIRECTION_CLOCKWISE,
                        D2D1_ARC_SIZE_SMALL));
                    sink->AddLine(D2D1::Point2F(cx - 2.5f * s, cy + 5.5f * s));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    // Arrowhead
                    sink->BeginFigure(D2D1::Point2F(cx - 2.0f * s, cy - 5.0f * s), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx - 6.0f * s, cy - 1.5f * s));
                    sink->AddLine(D2D1::Point2F(cx - 2.0f * s, cy + 2.0f * s));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    if (SUCCEEDED(sink->Close())) {
                        ComPtr<ID2D1StrokeStyle> style;
                        D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
                            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
                        factory->CreateStrokeStyle(&props, nullptr, 0, &style);
                        rt->DrawGeometry(geo.Get(), brush.Get(), stroke, style.Get());
                    }
                }
            }
            break;
        }
        case ToolbarAction::SaveAs: {
            // Download arrow + tray
            ComPtr<ID2D1StrokeStyle> style;
            D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
                D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
            factory->CreateStrokeStyle(&props, nullptr, 0, &style);
            rt->DrawLine(D2D1::Point2F(cx, cy - 6.5f * s), D2D1::Point2F(cx, cy + 2.2f * s), brush.Get(), stroke, style.Get());
            rt->DrawLine(D2D1::Point2F(cx - 3.8f * s, cy - 1.2f * s), D2D1::Point2F(cx, cy + 2.6f * s), brush.Get(), stroke, style.Get());
            rt->DrawLine(D2D1::Point2F(cx + 3.8f * s, cy - 1.2f * s), D2D1::Point2F(cx, cy + 2.6f * s), brush.Get(), stroke, style.Get());
            rt->DrawLine(D2D1::Point2F(cx - 6.0f * s, cy + 3.0f * s), D2D1::Point2F(cx - 6.0f * s, cy + 6.0f * s), brush.Get(), stroke, style.Get());
            rt->DrawLine(D2D1::Point2F(cx - 6.0f * s, cy + 6.0f * s), D2D1::Point2F(cx + 6.0f * s, cy + 6.0f * s), brush.Get(), stroke, style.Get());
            rt->DrawLine(D2D1::Point2F(cx + 6.0f * s, cy + 6.0f * s), D2D1::Point2F(cx + 6.0f * s, cy + 3.0f * s), brush.Get(), stroke, style.Get());
            break;
        }
        case ToolbarAction::Cancel: {
            ComPtr<ID2D1StrokeStyle> style;
            D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
            factory->CreateStrokeStyle(&props, nullptr, 0, &style);
            const float d = 5.2f * s;
            rt->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), brush.Get(), 2.0f * s, style.Get());
            rt->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), brush.Get(), 2.0f * s, style.Get());
            break;
        }
        case ToolbarAction::Done: {
            ComPtr<ID2D1StrokeStyle> style;
            D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
                D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
            factory->CreateStrokeStyle(&props, nullptr, 0, &style);
            ComPtr<ID2D1PathGeometry> geo;
            if (SUCCEEDED(factory->CreatePathGeometry(&geo))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(geo->Open(&sink))) {
                    sink->BeginFigure(D2D1::Point2F(cx - 6.2f * s, cy + 0.2f * s), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx - 1.8f * s, cy + 4.8f * s));
                    sink->AddLine(D2D1::Point2F(cx + 6.6f * s, cy - 4.8f * s));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    if (SUCCEEDED(sink->Close())) {
                        rt->DrawGeometry(geo.Get(), brush.Get(), 2.2f * s, style.Get());
                    }
                }
            }
            break;
        }
        default:
            break;
    }
}

bool IsActionActive(ToolbarAction action, ToolType activeTool) {
    switch (action) {
        case ToolbarAction::ToolRect: return activeTool == ToolType::Rect;
        case ToolbarAction::ToolEllipse: return activeTool == ToolType::Ellipse;
        case ToolbarAction::ToolArrow: return activeTool == ToolType::Arrow;
        case ToolbarAction::ToolPen: return activeTool == ToolType::Pen;
        case ToolbarAction::ToolMosaic: return activeTool == ToolType::Mosaic;
        case ToolbarAction::ToolText: return activeTool == ToolType::Text;
        default: return false;
    }
}

} // namespace

void ToolbarView::Layout(
    const D2D1_RECT_F& selectionRect,
    const RECT& monitorBounds,
    float uiScale,
    bool showSubBar,
    bool showColorPalette) {
    buttons_.clear();
    separatorsX_.clear();
    sizeDots_.clear();
    colorSwatches_.clear();

    subBarVisible_ = showSubBar;
    subBarShowsColors_ = showColorPalette;

    const float padX = 8.0f * uiScale;
    const float padY = 5.0f * uiScale;
    const float btnSize = 32.0f * uiScale;
    const float btnGap = 3.0f * uiScale;
    const float sepGap = 11.0f * uiScale;
    const float barH = btnSize + padY * 2.0f;
    const float gapY = 8.0f * uiScale;

    struct ItemDef {
        ToolbarAction action;
        const wchar_t* tip;
        bool isSep;
    };
    static constexpr ItemDef kItems[] = {
        {ToolbarAction::ToolRect, L"矩形", false},
        {ToolbarAction::ToolEllipse, L"圆圈", false},
        {ToolbarAction::ToolArrow, L"箭头", false},
        {ToolbarAction::ToolPen, L"涂鸦画笔", false},
        {ToolbarAction::ToolMosaic, L"马赛克", false},
        {ToolbarAction::ToolText, L"文字", false},
        {ToolbarAction::None, nullptr, true},
        {ToolbarAction::ScrollCapture, L"截长图 (滚动截图)", false},
        {ToolbarAction::Ocr, L"提取文字 (OCR)", false},
        {ToolbarAction::QrScan, L"识别二维码 (Q)", false},
        {ToolbarAction::Undo, L"撤销 (Ctrl+Z)", false},
        {ToolbarAction::SaveAs, L"另存为 (Ctrl+S)", false},
        {ToolbarAction::None, nullptr, true},
        {ToolbarAction::Cancel, L"取消 (Esc)", false},
        {ToolbarAction::Done, L"完成并复制 (Enter)", false},
    };

    float mainW = padX * 2.0f;
    for (size_t i = 0; i < std::size(kItems); ++i) {
        if (kItems[i].isSep) {
            mainW += sepGap;
        } else {
            mainW += btnSize;
            if (i + 1 < std::size(kItems) && !kItems[i + 1].isSep) {
                mainW += btnGap;
            }
        }
    }

    const float subH = 36.0f * uiScale;
    const float dotSlot = 24.0f * uiScale;
    const float swatchSlot = 24.0f * uiScale;
    float subW = padX * 2.0f + dotSlot * 3.0f;
    if (showColorPalette) {
        subW += sepGap + swatchSlot * static_cast<float>(kWeChatPalette.size());
    }

    const float monL = static_cast<float>(monitorBounds.left);
    const float monT = static_cast<float>(monitorBounds.top);
    const float monR = static_cast<float>(monitorBounds.right);
    const float monB = static_cast<float>(monitorBounds.bottom);
    const float margin = 8.0f * uiScale;

    const float totalBelowH = barH + (showSubBar ? (gapY * 0.75f + subH) : 0.0f);

    float barX = selectionRect.right - mainW;
    barX = std::clamp(barX, monL + margin, std::max(monL + margin, monR - mainW - margin));

    float barY = selectionRect.bottom + gapY;
    subBarAboveMain_ = false;
    if (barY + totalBelowH <= monB - margin) {
        // Fits comfortably below selection
    } else if (selectionRect.top - gapY - totalBelowH >= monT + margin) {
        // Flip above selection
        barY = selectionRect.top - gapY - barH;
        subBarAboveMain_ = true;
    } else {
        // Full-screen or tall selection: tuck neatly inside bottom-right of selection
        barY = std::min(selectionRect.bottom, monB) - barH - margin;
        if (showSubBar && barY - gapY * 0.75f - subH >= monT + margin) {
            subBarAboveMain_ = true;
        }
    }
    barY = std::clamp(barY, monT + margin, std::max(monT + margin, monB - barH - margin));

    mainBarRect_ = D2D1::RectF(barX, barY, barX + mainW, barY + barH);

    // Lay out main bar buttons
    float curX = barX + padX;
    for (size_t i = 0; i < std::size(kItems); ++i) {
        if (kItems[i].isSep) {
            separatorsX_.push_back(curX + sepGap * 0.5f);
            curX += sepGap;
        } else {
            buttons_.push_back(ButtonSlot{
                kItems[i].action,
                D2D1::RectF(curX, barY + padY, curX + btnSize, barY + padY + btnSize),
                kItems[i].tip});
            curX += btnSize;
            if (i + 1 < std::size(kItems) && !kItems[i + 1].isSep) {
                curX += btnGap;
            }
        }
    }

    // Lay out sub-bar
    if (showSubBar) {
        float subX = std::clamp(barX, monL + margin, std::max(monL + margin, monR - subW - margin));
        float subY = subBarAboveMain_
            ? (barY - gapY * 0.75f - subH)
            : (barY + barH + gapY * 0.75f);
        subY = std::clamp(subY, monT + margin, std::max(monT + margin, monB - subH - margin));
        subBarRect_ = D2D1::RectF(subX, subY, subX + subW, subY + subH);

        float sx = subX + padX;
        for (int i = 0; i < 3; ++i) {
            sizeDots_.push_back(SwatchSlot{
                i,
                D2D1::RectF(sx, subY + 4.0f * uiScale, sx + dotSlot, subY + subH - 4.0f * uiScale)});
            sx += dotSlot;
        }

        if (showColorPalette) {
            subBarSeparatorX_ = sx + sepGap * 0.5f;
            sx += sepGap;
            for (int i = 0; i < static_cast<int>(kWeChatPalette.size()); ++i) {
                colorSwatches_.push_back(SwatchSlot{
                    i,
                    D2D1::RectF(sx, subY + 4.0f * uiScale, sx + swatchSlot, subY + subH - 4.0f * uiScale)});
                sx += swatchSlot;
            }
        }
    } else {
        subBarRect_ = {};
    }
}

bool ToolbarView::HitTestBounds(D2D1_POINT_2F pt) const {
    if (PtInRectF(mainBarRect_, pt)) return true;
    if (subBarVisible_ && PtInRectF(subBarRect_, pt)) return true;
    return false;
}

ToolbarHit ToolbarView::HitTest(D2D1_POINT_2F pt) const {
    ToolbarHit hit{};
    for (const auto& b : buttons_) {
        if (PtInRectF(b.rect, pt)) {
            hit.action = b.action;
            return hit;
        }
    }
    if (subBarVisible_) {
        for (const auto& d : sizeDots_) {
            if (PtInRectF(d.rect, pt)) {
                hit.sizeTier = d.index;
                return hit;
            }
        }
        if (subBarShowsColors_) {
            for (const auto& c : colorSwatches_) {
                if (PtInRectF(c.rect, pt)) {
                    hit.colorIndex = c.index;
                    return hit;
                }
            }
        }
    }
    return hit;
}

void ToolbarView::UpdateHover(D2D1_POINT_2F pt) {
    const ToolbarHit hit = HitTest(pt);
    hoveredAction_ = hit.action;
    hoveredSizeTier_ = hit.sizeTier;
    hoveredColorIndex_ = hit.colorIndex;
}

void ToolbarView::Render(
    ID2D1RenderTarget* rt,
    ID2D1Factory* d2dFactory,
    IDWriteFactory* dwriteFactory,
    ToolType activeTool,
    int activeSizeTier,
    int activeColorIndex,
    bool canUndo,
    bool ocrBusy,
    bool qrBusy,
    float uiScale) const {
    if (!rt || !d2dFactory) return;

    ComPtr<ID2D1SolidColorBrush> bgBrush;
    ComPtr<ID2D1SolidColorBrush> shadowBrush;
    ComPtr<ID2D1SolidColorBrush> borderBrush;
    ComPtr<ID2D1SolidColorBrush> hoverBrush;
    ComPtr<ID2D1SolidColorBrush> activeBgBrush;
    ComPtr<ID2D1SolidColorBrush> greenBrush;
    ComPtr<ID2D1SolidColorBrush> sepBrush;
    ComPtr<ID2D1SolidColorBrush> whiteBrush;

    rt->CreateSolidColorBrush(D2D1::ColorF(0.14f, 0.15f, 0.17f, 0.96f), &bgBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.32f), &shadowBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f), &borderBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f), &hoverBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(0.03f, 0.76f, 0.38f, 0.22f), &activeBgBrush);
    rt->CreateSolidColorBrush(ColorFromHex(0x07C160), &greenBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f), &sepBrush);
    rt->CreateSolidColorBrush(ColorFromHex(0xFFFFFF), &whiteBrush);

    const float radius = 8.0f * uiScale;

    auto drawPanel = [&](const D2D1_RECT_F& rect) {
        D2D1_RECT_F sh = D2D1::RectF(rect.left, rect.top + 3.0f * uiScale, rect.right, rect.bottom + 4.0f * uiScale);
        rt->FillRoundedRectangle(D2D1::RoundedRect(sh, radius, radius), shadowBrush.Get());
        rt->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), bgBrush.Get());
        rt->DrawRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), borderBrush.Get(), 1.0f);
    };

    // 1. Main toolbar background
    drawPanel(mainBarRect_);

    // Separators
    for (float sx : separatorsX_) {
        rt->DrawLine(
            D2D1::Point2F(sx, mainBarRect_.top + 9.0f * uiScale),
            D2D1::Point2F(sx, mainBarRect_.bottom - 9.0f * uiScale),
            sepBrush.Get(),
            1.0f);
    }

    // Main buttons
    const ButtonSlot* hoveredSlot = nullptr;
    for (const auto& b : buttons_) {
        const bool isHover = (hoveredAction_ == b.action);
        const bool isActive = IsActionActive(b.action, activeTool);
        const bool isDisabled = (b.action == ToolbarAction::Undo && !canUndo) ||
                                (b.action == ToolbarAction::Ocr && ocrBusy) ||
                                (b.action == ToolbarAction::QrScan && qrBusy);

        if (isHover) {
            hoveredSlot = &b;
        }

        const float btnR = 5.0f * uiScale;
        if (b.action == ToolbarAction::Done) {
            ComPtr<ID2D1SolidColorBrush> doneBg;
            rt->CreateSolidColorBrush(
                isHover ? ColorFromHex(0x09D36B) : ColorFromHex(0x07C160), &doneBg);
            rt->FillRoundedRectangle(D2D1::RoundedRect(b.rect, btnR, btnR), doneBg.Get());
        } else if (isActive) {
            rt->FillRoundedRectangle(D2D1::RoundedRect(b.rect, btnR, btnR), activeBgBrush.Get());
        } else if (isHover && !isDisabled) {
            if (b.action == ToolbarAction::Cancel) {
                ComPtr<ID2D1SolidColorBrush> cancelHover;
                rt->CreateSolidColorBrush(D2D1::ColorF(0.95f, 0.30f, 0.30f, 0.25f), &cancelHover);
                rt->FillRoundedRectangle(D2D1::RoundedRect(b.rect, btnR, btnR), cancelHover.Get());
            } else {
                rt->FillRoundedRectangle(D2D1::RoundedRect(b.rect, btnR, btnR), hoverBrush.Get());
            }
        }

        D2D1_COLOR_F iconColor = ColorFromHex(0xE8EAEF);
        if (b.action == ToolbarAction::Done) {
            iconColor = ColorFromHex(0xFFFFFF);
        } else if (b.action == ToolbarAction::Cancel && isHover) {
            iconColor = ColorFromHex(0xFF6B6B);
        } else if (isActive) {
            iconColor = ColorFromHex(0x07C160);
        } else if (isDisabled) {
            iconColor = D2D1::ColorF(0.55f, 0.57f, 0.60f, 0.45f);
        }

        DrawButtonIcon(rt, d2dFactory, dwriteFactory, b.action, b.rect, iconColor, uiScale);
    }

    // 2. Property sub-bar
    if (subBarVisible_) {
        drawPanel(subBarRect_);

        static constexpr float kDotRadii[3] = {2.8f, 4.6f, 6.6f};
        for (const auto& d : sizeDots_) {
            const float cx = (d.rect.left + d.rect.right) * 0.5f;
            const float cy = (d.rect.top + d.rect.bottom) * 0.5f;
            const bool isAct = (d.index == activeSizeTier);
            const bool isHov = (d.index == hoveredSizeTier_);
            if (isHov && !isAct) {
                rt->FillRoundedRectangle(D2D1::RoundedRect(d.rect, 4.0f * uiScale, 4.0f * uiScale), hoverBrush.Get());
            }
            ComPtr<ID2D1SolidColorBrush> dotBrush;
            rt->CreateSolidColorBrush(
                isAct ? ColorFromHex(0x07C160) : ColorFromHex(0xC8CDD5), &dotBrush);
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), kDotRadii[d.index] * uiScale, kDotRadii[d.index] * uiScale), dotBrush.Get());
        }

        if (subBarShowsColors_) {
            rt->DrawLine(
                D2D1::Point2F(subBarSeparatorX_, subBarRect_.top + 8.0f * uiScale),
                D2D1::Point2F(subBarSeparatorX_, subBarRect_.bottom - 8.0f * uiScale),
                sepBrush.Get(),
                1.0f);

            for (const auto& c : colorSwatches_) {
                const float cx = (c.rect.left + c.rect.right) * 0.5f;
                const float cy = (c.rect.top + c.rect.bottom) * 0.5f;
                const bool isAct = (c.index == activeColorIndex);
                const bool isHov = (c.index == hoveredColorIndex_);

                const float swR = (isAct ? 7.0f : 6.2f) * uiScale;
                ComPtr<ID2D1SolidColorBrush> swBrush;
                rt->CreateSolidColorBrush(ColorFromHex(kWeChatPalette[c.index].hex), &swBrush);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), swR, swR), swBrush.Get());

                if (isAct) {
                    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), swR + 2.2f * uiScale, swR + 2.2f * uiScale), whiteBrush.Get(), 1.8f * uiScale);
                } else if (isHov || kWeChatPalette[c.index].hex == 0x1A1A1A) {
                    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), swR + 0.8f * uiScale, swR + 0.8f * uiScale), borderBrush.Get(), 1.2f * uiScale);
                }
            }
        }
    }

    // 3. Crisp floating tooltip for hovered main button
    if (hoveredSlot && hoveredSlot->tooltip && dwriteFactory) {
        const std::wstring tip = hoveredSlot->tooltip;
        ComPtr<IDWriteTextFormat> fmt;
        if (SUCCEEDED(dwriteFactory->CreateTextFormat(
                L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, 11.5f * uiScale, L"zh-CN", &fmt))) {
            ComPtr<IDWriteTextLayout> layout;
            if (SUCCEEDED(dwriteFactory->CreateTextLayout(
                    tip.c_str(), static_cast<UINT32>(tip.size()), fmt.Get(), 260.0f * uiScale, 30.0f * uiScale, &layout))) {
                DWRITE_TEXT_METRICS m{};
                layout->GetMetrics(&m);
                const float tw = m.width + 14.0f * uiScale;
                const float th = m.height + 8.0f * uiScale;
                const float cx = (hoveredSlot->rect.left + hoveredSlot->rect.right) * 0.5f;
                const float ty = subBarAboveMain_
                    ? (mainBarRect_.bottom + 6.0f * uiScale)
                    : (mainBarRect_.top - th - 6.0f * uiScale);
                D2D1_RECT_F tipRect = D2D1::RectF(cx - tw * 0.5f, ty, cx + tw * 0.5f, ty + th);
                rt->FillRoundedRectangle(D2D1::RoundedRect(tipRect, 4.0f * uiScale, 4.0f * uiScale), bgBrush.Get());
                rt->DrawRoundedRectangle(D2D1::RoundedRect(tipRect, 4.0f * uiScale, 4.0f * uiScale), borderBrush.Get(), 1.0f);
                rt->DrawTextLayout(D2D1::Point2F(tipRect.left + 7.0f * uiScale, tipRect.top + 4.0f * uiScale), layout.Get(), whiteBrush.Get());
            }
        }
    }
}

} // namespace justsnip

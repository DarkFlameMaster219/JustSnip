#include "annotation/AnnotationRenderer.h"
#include "annotation/AnnotationManager.h"

#include <algorithm>
#include <cmath>

namespace justsnip {

using Microsoft::WRL::ComPtr;

bool AnnotationRenderer::BuildWeChatArrowGeometry(
    ID2D1Factory* factory,
    D2D1_POINT_2F start,
    D2D1_POINT_2F end,
    float strokeWidth,
    ID2D1PathGeometry** outGeometry) {
    if (!factory || !outGeometry) {
        return false;
    }
    const float dx = end.x - start.x;
    const float dy = end.y - start.y;
    const float len = std::hypot(dx, dy);
    if (len < 3.0f) {
        return false;
    }

    const float ux = dx / len;
    const float uy = dy / len;
    const float px = -uy; // Perpendicular unit vector
    const float py = ux;

    // WeChat-style tapered arrow proportions
    const float headLen = std::clamp(strokeWidth * 4.4f + 6.0f, 14.0f, len * 0.48f);
    const float headHalfW = std::clamp(strokeWidth * 2.0f + 3.0f, 7.0f, headLen * 0.65f);
    const float neckHalfW = std::clamp(strokeWidth * 0.72f + 1.0f, 2.2f, headHalfW * 0.48f);
    const float tailHalfW = std::clamp(strokeWidth * 0.25f, 0.8f, neckHalfW * 0.5f);
    const float notchDist = headLen * 0.82f; // Slight inward sweep on the arrow wings

    const D2D1_POINT_2F tailL{start.x + px * tailHalfW, start.y + py * tailHalfW};
    const D2D1_POINT_2F tailR{start.x - px * tailHalfW, start.y - py * tailHalfW};

    const float neckX = end.x - ux * notchDist;
    const float neckY = end.y - uy * notchDist;
    const D2D1_POINT_2F neckL{neckX + px * neckHalfW, neckY + py * neckHalfW};
    const D2D1_POINT_2F neckR{neckX - px * neckHalfW, neckY - py * neckHalfW};

    const float wingX = end.x - ux * headLen;
    const float wingY = end.y - uy * headLen;
    const D2D1_POINT_2F wingL{wingX + px * headHalfW, wingY + py * headHalfW};
    const D2D1_POINT_2F wingR{wingX - px * headHalfW, wingY - py * headHalfW};

    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(&geo))) {
        return false;
    }
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) {
        return false;
    }

    sink->BeginFigure(tailL, D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(neckL);
    sink->AddLine(wingL);
    sink->AddLine(end);
    sink->AddLine(wingR);
    sink->AddLine(neckR);
    sink->AddLine(tailR);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);

    if (FAILED(sink->Close())) {
        return false;
    }

    *outGeometry = geo.Detach();
    return true;
}

bool AnnotationRenderer::BuildSmoothStrokeGeometry(
    ID2D1Factory* factory,
    const std::vector<D2D1_POINT_2F>& points,
    ID2D1PathGeometry** outGeometry) {
    if (!factory || !outGeometry || points.empty()) {
        return false;
    }

    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(&geo))) {
        return false;
    }
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) {
        return false;
    }

    sink->BeginFigure(points[0], D2D1_FIGURE_BEGIN_HOLLOW);
    if (points.size() == 1) {
        sink->AddLine(D2D1::Point2F(points[0].x + 0.1f, points[0].y + 0.1f));
    } else if (points.size() == 2) {
        sink->AddLine(points[1]);
    } else {
        for (size_t i = 1; i + 1 < points.size(); ++i) {
            D2D1_POINT_2F mid{
                (points[i].x + points[i + 1].x) * 0.5f,
                (points[i].y + points[i + 1].y) * 0.5f};
            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(points[i], mid));
        }
        sink->AddLine(points.back());
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);

    if (FAILED(sink->Close())) {
        return false;
    }

    *outGeometry = geo.Detach();
    return true;
}

D2D1_RECT_F AnnotationRenderer::MeasureTextBounds(
    IDWriteFactory* dwriteFactory,
    const std::wstring& text,
    float fontSize,
    D2D1_POINT_2F origin,
    float maxWidth) {
    if (!dwriteFactory || text.empty()) {
        return D2D1::RectF(origin.x, origin.y, origin.x + 20.0f, origin.y + fontSize * 1.3f);
    }

    ComPtr<IDWriteTextFormat> fmt;
    if (FAILED(dwriteFactory->CreateTextFormat(
            L"Microsoft YaHei UI",
            nullptr,
            DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            fontSize,
            L"zh-CN",
            &fmt))) {
        return D2D1::RectF(origin.x, origin.y, origin.x + 120.0f, origin.y + fontSize * 1.4f);
    }

    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwriteFactory->CreateTextLayout(
            text.c_str(),
            static_cast<UINT32>(text.size()),
            fmt.Get(),
            std::max(60.0f, maxWidth),
            4000.0f,
            &layout))) {
        return D2D1::RectF(origin.x, origin.y, origin.x + 120.0f, origin.y + fontSize * 1.4f);
    }

    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) {
        return D2D1::RectF(origin.x, origin.y, origin.x + 120.0f, origin.y + fontSize * 1.4f);
    }

    return D2D1::RectF(
        origin.x,
        origin.y,
        origin.x + std::max(24.0f, metrics.widthIncludingTrailingWhitespace + 6.0f),
        origin.y + std::max(fontSize * 1.3f, metrics.height + 4.0f));
}

void AnnotationRenderer::DrawAnnotation(
    ID2D1RenderTarget* rt,
    ID2D1Factory* d2dFactory,
    IDWriteFactory* dwriteFactory,
    ID2D1BitmapBrush* mosaicBrush,
    ID2D1StrokeStyle* roundStrokeStyle,
    const Annotation& item) {
    if (!rt) return;

    switch (item.kind) {
        case AnnotationKind::Rect: {
            const D2D1_RECT_F r = NormalizeRectF(item.bounds);
            if ((r.right - r.left) < 1.0f && (r.bottom - r.top) < 1.0f) return;
            ComPtr<ID2D1SolidColorBrush> brush;
            if (SUCCEEDED(rt->CreateSolidColorBrush(item.color, &brush))) {
                rt->DrawRectangle(r, brush.Get(), item.strokeWidth);
            }
            break;
        }
        case AnnotationKind::Ellipse: {
            const D2D1_RECT_F r = NormalizeRectF(item.bounds);
            const float rx = (r.right - r.left) * 0.5f;
            const float ry = (r.bottom - r.top) * 0.5f;
            if (rx < 0.5f && ry < 0.5f) return;
            ComPtr<ID2D1SolidColorBrush> brush;
            if (SUCCEEDED(rt->CreateSolidColorBrush(item.color, &brush))) {
                D2D1_ELLIPSE el = D2D1::Ellipse(
                    D2D1::Point2F((r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f),
                    rx,
                    ry);
                rt->DrawEllipse(el, brush.Get(), item.strokeWidth);
            }
            break;
        }
        case AnnotationKind::Arrow: {
            ComPtr<ID2D1PathGeometry> geo;
            if (BuildWeChatArrowGeometry(d2dFactory, item.startPt, item.endPt, item.strokeWidth, &geo)) {
                ComPtr<ID2D1SolidColorBrush> brush;
                if (SUCCEEDED(rt->CreateSolidColorBrush(item.color, &brush))) {
                    rt->FillGeometry(geo.Get(), brush.Get());
                }
            }
            break;
        }
        case AnnotationKind::Pen: {
            ComPtr<ID2D1PathGeometry> geo;
            if (BuildSmoothStrokeGeometry(d2dFactory, item.points, &geo)) {
                ComPtr<ID2D1SolidColorBrush> brush;
                if (SUCCEEDED(rt->CreateSolidColorBrush(item.color, &brush))) {
                    rt->DrawGeometry(geo.Get(), brush.Get(), item.strokeWidth, roundStrokeStyle);
                }
            }
            break;
        }
        case AnnotationKind::Mosaic: {
            if (!mosaicBrush) return;
            ComPtr<ID2D1PathGeometry> geo;
            if (BuildSmoothStrokeGeometry(d2dFactory, item.points, &geo)) {
                rt->DrawGeometry(geo.Get(), mosaicBrush, item.strokeWidth, roundStrokeStyle);
            }
            break;
        }
        case AnnotationKind::Text: {
            if (!dwriteFactory || item.text.empty()) return;
            ComPtr<IDWriteTextFormat> fmt;
            if (FAILED(dwriteFactory->CreateTextFormat(
                    L"Microsoft YaHei UI",
                    nullptr,
                    DWRITE_FONT_WEIGHT_SEMI_BOLD,
                    DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL,
                    item.fontSize,
                    L"zh-CN",
                    &fmt))) {
                return;
            }
            const float boxW = std::max(80.0f, item.bounds.right - item.bounds.left + 20.0f);
            const float boxH = std::max(item.fontSize * 1.6f, item.bounds.bottom - item.bounds.top + 20.0f);
            ComPtr<IDWriteTextLayout> layout;
            if (FAILED(dwriteFactory->CreateTextLayout(
                    item.text.c_str(),
                    static_cast<UINT32>(item.text.size()),
                    fmt.Get(),
                    boxW,
                    boxH,
                    &layout))) {
                return;
            }
            // Subtle shadow for crisp legibility on any background
            ComPtr<ID2D1SolidColorBrush> shadowBrush;
            if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.35f), &shadowBrush))) {
                rt->DrawTextLayout(
                    D2D1::Point2F(item.bounds.left + 1.0f, item.bounds.top + 1.0f),
                    layout.Get(),
                    shadowBrush.Get());
            }
            ComPtr<ID2D1SolidColorBrush> textBrush;
            if (SUCCEEDED(rt->CreateSolidColorBrush(item.color, &textBrush))) {
                rt->DrawTextLayout(
                    D2D1::Point2F(item.bounds.left, item.bounds.top),
                    layout.Get(),
                    textBrush.Get());
            }
            break;
        }
    }
}

void AnnotationRenderer::DrawAnnotations(
    ID2D1RenderTarget* rt,
    ID2D1Factory* d2dFactory,
    IDWriteFactory* dwriteFactory,
    ID2D1BitmapBrush* mosaicBrush,
    const std::vector<Annotation>& items,
    const Annotation* activeDraft) {
    if (!rt || !d2dFactory) return;

    ComPtr<ID2D1StrokeStyle> roundStyle;
    D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND);
    d2dFactory->CreateStrokeStyle(&props, nullptr, 0, &roundStyle);

    for (const auto& item : items) {
        DrawAnnotation(rt, d2dFactory, dwriteFactory, mosaicBrush, roundStyle.Get(), item);
    }
    if (activeDraft) {
        DrawAnnotation(rt, d2dFactory, dwriteFactory, mosaicBrush, roundStyle.Get(), *activeDraft);
    }
}

void AnnotationRenderer::DrawSelectionHandles(
    ID2D1RenderTarget* rt,
    ID2D1Factory* d2dFactory,
    const Annotation& item,
    float uiScale) {
    if (!rt || !d2dFactory) return;

    ComPtr<ID2D1SolidColorBrush> accentBrush;
    ComPtr<ID2D1SolidColorBrush> whiteBrush;
    if (FAILED(rt->CreateSolidColorBrush(ColorFromHex(0x07C160), &accentBrush)) ||
        FAILED(rt->CreateSolidColorBrush(ColorFromHex(0xFFFFFF), &whiteBrush))) {
        return;
    }

    ComPtr<ID2D1StrokeStyle> dashStyle;
    D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_FLAT,
        D2D1_CAP_STYLE_FLAT,
        D2D1_CAP_STYLE_FLAT,
        D2D1_LINE_JOIN_MITER,
        10.0f,
        D2D1_DASH_STYLE_DASH);
    d2dFactory->CreateStrokeStyle(&props, nullptr, 0, &dashStyle);

    const float handleR = 4.5f * uiScale;
    auto drawHandle = [&](D2D1_POINT_2F p) {
        D2D1_ELLIPSE el = D2D1::Ellipse(p, handleR, handleR);
        rt->FillEllipse(el, whiteBrush.Get());
        rt->DrawEllipse(el, accentBrush.Get(), 1.8f * uiScale);
    };

    if (item.kind == AnnotationKind::Rect || item.kind == AnnotationKind::Ellipse) {
        const D2D1_RECT_F r = NormalizeRectF(item.bounds);
        D2D1_RECT_F outline = D2D1::RectF(r.left - 3.0f, r.top - 3.0f, r.right + 3.0f, r.bottom + 3.0f);
        rt->DrawRectangle(outline, accentBrush.Get(), 1.2f * uiScale, dashStyle.Get());
        for (const auto& pt : AnnotationManager::GetRectHandles(r)) {
            drawHandle(pt);
        }
    } else if (item.kind == AnnotationKind::Arrow) {
        rt->DrawLine(item.startPt, item.endPt, accentBrush.Get(), 1.2f * uiScale, dashStyle.Get());
        drawHandle(item.startPt);
        drawHandle(item.endPt);
    } else if (item.kind == AnnotationKind::Text) {
        const D2D1_RECT_F r = NormalizeRectF(item.bounds);
        D2D1_RECT_F outline = D2D1::RectF(r.left - 4.0f, r.top - 4.0f, r.right + 4.0f, r.bottom + 4.0f);
        rt->DrawRectangle(outline, accentBrush.Get(), 1.5f * uiScale, dashStyle.Get());
    } else if (item.kind == AnnotationKind::Pen && !item.points.empty()) {
        float minX = item.points[0].x, maxX = item.points[0].x;
        float minY = item.points[0].y, maxY = item.points[0].y;
        for (const auto& p : item.points) {
            minX = std::min(minX, p.x);
            maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
        D2D1_RECT_F outline = D2D1::RectF(minX - 6.0f, minY - 6.0f, maxX + 6.0f, maxY + 6.0f);
        rt->DrawRectangle(outline, accentBrush.Get(), 1.2f * uiScale, dashStyle.Get());
    }
}

} // namespace justsnip

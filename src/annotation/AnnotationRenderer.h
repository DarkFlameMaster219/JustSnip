#pragma once

#include "annotation/AnnotationTypes.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <vector>

namespace justsnip {

class AnnotationRenderer {
public:
    static bool BuildWeChatArrowGeometry(
        ID2D1Factory* factory,
        D2D1_POINT_2F start,
        D2D1_POINT_2F end,
        float strokeWidth,
        ID2D1PathGeometry** outGeometry);

    static bool BuildSmoothStrokeGeometry(
        ID2D1Factory* factory,
        const std::vector<D2D1_POINT_2F>& points,
        ID2D1PathGeometry** outGeometry);

    static D2D1_RECT_F MeasureTextBounds(
        IDWriteFactory* dwriteFactory,
        const std::wstring& text,
        float fontSize,
        D2D1_POINT_2F origin,
        float maxWidth = 2000.0f);

    static void DrawAnnotation(
        ID2D1RenderTarget* rt,
        ID2D1Factory* d2dFactory,
        IDWriteFactory* dwriteFactory,
        ID2D1BitmapBrush* mosaicBrush,
        ID2D1StrokeStyle* roundStrokeStyle,
        const Annotation& item);

    static void DrawAnnotations(
        ID2D1RenderTarget* rt,
        ID2D1Factory* d2dFactory,
        IDWriteFactory* dwriteFactory,
        ID2D1BitmapBrush* mosaicBrush,
        const std::vector<Annotation>& items,
        const Annotation* activeDraft = nullptr);

    // Draws interactive selection dashed outline & resize/endpoint handles (live overlay only)
    static void DrawSelectionHandles(
        ID2D1RenderTarget* rt,
        ID2D1Factory* d2dFactory,
        const Annotation& item,
        float uiScale);
};

} // namespace justsnip

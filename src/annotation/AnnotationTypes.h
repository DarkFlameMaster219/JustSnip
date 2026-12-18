#pragma once

#include <d2d1.h>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace justsnip {

enum class ToolType {
    None = 0,
    Rect,
    Ellipse,
    Arrow,
    Pen,
    Mosaic,
    Text
};

enum class AnnotationKind {
    Rect,
    Ellipse,
    Arrow,
    Pen,
    Mosaic,
    Text
};

enum class EditHandle {
    None = 0,
    MoveBody,
    ResizeNW,
    ResizeN,
    ResizeNE,
    ResizeE,
    ResizeSE,
    ResizeS,
    ResizeSW,
    ResizeW,
    ArrowStart,
    ArrowEnd
};

struct PaletteColor {
    uint32_t hex;
    const wchar_t* name;
};

inline constexpr std::array<PaletteColor, 8> kWeChatPalette = {{
    {0xFA5151, L"红色"},
    {0xFFC300, L"黄色"},
    {0x07C160, L"绿色"},
    {0x10AEFF, L"蓝色"},
    {0x6467F0, L"紫色"},
    {0xFFFFFF, L"白色"},
    {0x888888, L"灰色"},
    {0x1A1A1A, L"黑色"},
}};

inline D2D1_COLOR_F ColorFromHex(uint32_t rgb, float alpha = 1.0f) {
    return D2D1::ColorF(
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        alpha);
}

inline float ShapeStrokeForTier(int tier) {
    switch (tier) {
        case 0: return 2.5f;
        case 2: return 7.5f;
        default: return 4.5f;
    }
}

inline float MosaicWidthForTier(int tier) {
    switch (tier) {
        case 0: return 16.0f;
        case 2: return 40.0f;
        default: return 26.0f;
    }
}

inline float FontSizeForTier(int tier) {
    switch (tier) {
        case 0: return 16.0f;
        case 2: return 34.0f;
        default: return 24.0f;
    }
}

inline D2D1_RECT_F NormalizeRectF(D2D1_RECT_F r) {
    if (r.left > r.right) std::swap(r.left, r.right);
    if (r.top > r.bottom) std::swap(r.top, r.bottom);
    return r;
}

struct Annotation {
    uint32_t id = 0;
    AnnotationKind kind = AnnotationKind::Rect;
    D2D1_COLOR_F color = ColorFromHex(0xFA5151);
    int sizeTier = 1;
    float strokeWidth = 4.5f;
    float fontSize = 24.0f;
    D2D1_RECT_F bounds{};
    D2D1_POINT_2F startPt{};
    D2D1_POINT_2F endPt{};
    std::vector<D2D1_POINT_2F> points;
    std::wstring text;
};

} // namespace justsnip

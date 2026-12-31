#include "annotation/AnnotationManager.h"
#include "annotation/AnnotationRenderer.h"
#include "capture/ScreenCapture.h"
#include "capture/WindowDetector.h"
#include "export/ImageExporter.h"
#include "ocr/OcrTextNormalizer.h"
#include "qr/QrDecoder.h"
#include "scroll/ImageStitcher.h"

#include <d2d1.h>
#include <objbase.h>
#include <wrl/client.h>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>

using namespace justsnip;
using Microsoft::WRL::ComPtr;

namespace {

int g_failures = 0;

void Check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "[FAIL] Line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define EXPECT(cond) Check((cond), #cond, __LINE__)

void TestWindowDetector() {
    WindowDetector det;
    DetectedWindow frontWin{};
    frontWin.visualBounds = RECT{100, 100, 500, 400};
    frontWin.childRegions.push_back(RECT{140, 160, 300, 320});

    DetectedWindow backWin{};
    backWin.visualBounds = RECT{50, 50, 700, 600};
    backWin.childRegions.push_back(RECT{180, 180, 450, 450});

    std::vector<RECT> monitors = {RECT{0, 0, 1920, 1080}};
    det.SetSnapshotForTesting({frontWin, backWin}, monitors, 1920, 1080);

    // Inside frontWin child region -> selects frontWin child, NOT backWin
    RECT r1 = det.HitTest(200, 220, true);
    EXPECT(r1.left == 140 && r1.top == 160 && r1.right == 300 && r1.bottom == 320);

    // Near frontWin titlebar (top < 28px) -> selects entire frontWin
    RECT r2 = det.HitTest(200, 112, true);
    EXPECT(r2.left == 100 && r2.top == 100 && r2.right == 500 && r2.bottom == 400);

    // Prefer top-level mode (preferChildRegion = false) -> selects entire frontWin
    RECT r3 = det.HitTest(200, 220, false);
    EXPECT(r3.left == 100 && r3.top == 100 && r3.right == 500 && r3.bottom == 400);

    // Outside frontWin, inside backWin
    RECT r4 = det.HitTest(600, 500, true);
    EXPECT(r4.left == 50 && r4.top == 50 && r4.right == 700 && r4.bottom == 600);

    // Empty desktop -> falls back to monitor rect
    RECT r5 = det.HitTest(1500, 900, true);
    EXPECT(r5.left == 0 && r5.top == 0 && r5.right == 1920 && r5.bottom == 1080);
}

void TestMosaicAndPixelSampling() {
    CapturedFrame frame{};
    frame.width = 16;
    frame.height = 16;
    frame.stride = 16 * 4;
    frame.pixels.resize(16 * 16 * 4, 0);

    // Fill top-left 8x8 quadrant with alternating red (200,0,0) & blue (0,0,200) -> avg (100,0,100)
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const size_t idx = (y * 16 + x) * 4;
            if ((x + y) % 2 == 0) {
                frame.pixels[idx + 0] = 0;   // B
                frame.pixels[idx + 1] = 0;   // G
                frame.pixels[idx + 2] = 200; // R
                frame.pixels[idx + 3] = 255; // A
            } else {
                frame.pixels[idx + 0] = 200; // B
                frame.pixels[idx + 1] = 0;   // G
                frame.pixels[idx + 2] = 0;   // R
                frame.pixels[idx + 3] = 255; // A
            }
        }
    }

    const PixelRgb p0 = frame.SamplePixel(0, 0);
    EXPECT(p0.r == 200 && p0.g == 0 && p0.b == 0);
    const PixelRgb pClamp = frame.SamplePixel(-10, 999);
    EXPECT(pClamp.r == 0 || pClamp.r == 200);

    frame.EnsureMosaic(8);
    EXPECT(frame.mosaicPixels.size() == frame.pixels.size());
    EXPECT(frame.mosaicPixels[0] == 100); // avg B
    EXPECT(frame.mosaicPixels[1] == 0);   // avg G
    EXPECT(frame.mosaicPixels[2] == 100); // avg R
    EXPECT(frame.mosaicPixels[3] == 255); // opaque A
}

void TestAnnotationManagerUndoRedo() {
    AnnotationManager mgr;

    Annotation rect{};
    rect.kind = AnnotationKind::Rect;
    rect.bounds = D2D1::RectF(200.0f, 180.0f, 100.0f, 100.0f); // Unnormalized
    rect.strokeWidth = 4.5f;
    const uint32_t rectId = mgr.AddAnnotation(rect);
    EXPECT(rectId == 1);
    EXPECT(mgr.Items().size() == 1);
    EXPECT(std::fabs(mgr.Items()[0].bounds.left - 100.0f) < 0.01f);
    EXPECT(std::fabs(mgr.Items()[0].bounds.right - 200.0f) < 0.01f);

    const auto handles = AnnotationManager::GetRectHandles(mgr.Items()[0].bounds);
    EXPECT(std::fabs(handles[0].x - 100.0f) < 0.01f && std::fabs(handles[0].y - 100.0f) < 0.01f); // NW
    EXPECT(std::fabs(handles[4].x - 200.0f) < 0.01f && std::fabs(handles[4].y - 180.0f) < 0.01f); // SE

    Annotation arrow{};
    arrow.kind = AnnotationKind::Arrow;
    arrow.startPt = D2D1::Point2F(300.0f, 300.0f);
    arrow.endPt = D2D1::Point2F(420.0f, 360.0f);
    arrow.strokeWidth = 4.5f;
    mgr.AddAnnotation(arrow);

    Annotation mosaic{};
    mosaic.kind = AnnotationKind::Mosaic;
    mosaic.points = {D2D1::Point2F(100.0f, 100.0f), D2D1::Point2F(200.0f, 100.0f)};
    mgr.AddAnnotation(mosaic);

    EXPECT(mgr.Items().size() == 3);
    EXPECT(mgr.CanUndo());
    EXPECT(!mgr.CanRedo());

    // Undo twice -> 1 item left
    EXPECT(mgr.Undo());
    EXPECT(mgr.Items().size() == 2);
    EXPECT(mgr.CanRedo());
    EXPECT(mgr.Undo());
    EXPECT(mgr.Items().size() == 1);

    // Redo restores arrow
    EXPECT(mgr.Redo());
    EXPECT(mgr.Items().size() == 2);
    EXPECT(mgr.Items().back().kind == AnnotationKind::Arrow);

    // Adding a new annotation clears redo stack
    Annotation text{};
    text.kind = AnnotationKind::Text;
    text.text = L"JustSnip";
    mgr.AddAnnotation(text);
    EXPECT(mgr.Items().size() == 3);
    EXPECT(!mgr.CanRedo());
}

void TestArrowGeometryAndImageExport() {
    ComPtr<ID2D1Factory> factory;
    EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));

    ComPtr<ID2D1PathGeometry> geo;
    EXPECT(AnnotationRenderer::BuildWeChatArrowGeometry(
        factory.Get(), D2D1::Point2F(10.0f, 10.0f), D2D1::Point2F(110.0f, 60.0f), 4.5f, &geo));
    EXPECT(geo != nullptr);

    ComPtr<ID2D1PathGeometry> degGeo;
    EXPECT(!AnnotationRenderer::BuildWeChatArrowGeometry(
        factory.Get(), D2D1::Point2F(10.0f, 10.0f), D2D1::Point2F(11.0f, 10.0f), 4.5f, &degGeo));

    // Create a pure black 120x80 frame and draw a red filled arrow inside selection [10..110, 10..70]
    CapturedFrame frame{};
    frame.width = 120;
    frame.height = 80;
    frame.stride = 120 * 4;
    frame.pixels.resize(120 * 80 * 4, 0);
    for (size_t i = 0; i < frame.pixels.size(); i += 4) {
        frame.pixels[i + 3] = 255;
    }

    Annotation arrow{};
    arrow.kind = AnnotationKind::Arrow;
    arrow.color = ColorFromHex(0xFA5151);
    arrow.strokeWidth = 6.0f;
    arrow.startPt = D2D1::Point2F(20.0f, 40.0f);
    arrow.endPt = D2D1::Point2F(95.0f, 40.0f);

    RenderedSelection out{};
    EXPECT(ImageExporter::RenderSelection(frame, {arrow}, RECT{10, 10, 110, 70}, out));
    EXPECT(out.IsValid());
    EXPECT(out.width == 100 && out.height == 60);

    // Check pixel along the arrow shaft (overlay x=70, y=40 -> cropped x=60, y=30) has bright red!
    const size_t idx = (30 * out.width + 60) * 4;
    EXPECT(out.pixels[idx + 2] > 200); // Red channel painted by offscreen Direct2D!
    EXPECT(out.pixels[idx + 3] == 255);

    // In-memory PNG encoding check
    std::vector<uint8_t> png;
    EXPECT(ImageExporter::EncodeToPngBytes(out, png));
    EXPECT(png.size() > 64);
    EXPECT(png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');

    // Bottom-up CF_DIB payload check
    std::vector<uint8_t> dib;
    EXPECT(ImageExporter::BuildDibBytes(out, dib));
    EXPECT(dib.size() == sizeof(BITMAPINFOHEADER) + static_cast<size_t>(out.stride) * out.height);
    BITMAPINFOHEADER bih{};
    std::memcpy(&bih, dib.data(), sizeof(bih));
    EXPECT(bih.biWidth == 100 && bih.biHeight == 60 && bih.biBitCount == 32 && bih.biCompression == BI_RGB);
}

void TestOcrTextNormalizer() {
    EXPECT(OcrTextNormalizer::NormalizeLine(L"微 信 截 图 工 具") == L"微信截图工具");
    EXPECT(OcrTextNormalizer::NormalizeLine(L"Hello World 2026") == L"Hello World 2026");
    EXPECT(OcrTextNormalizer::NormalizeLine(L"  支 持 JustSnip 截 图 ， 超 轻 量 。 ") == L"支持 JustSnip 截图，超轻量。");

    const std::wstring joined = OcrTextNormalizer::JoinLines({L"第 一 行", L"   ", L"Second Line"});
    EXPECT(joined == L"第一行\r\nSecond Line");
}

std::vector<uint8_t> MakeTexturedDoc(int w, int h) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * 4 * h, 0);
    for (int y = 0; y < h; ++y) {
        const int lineBand = y / 18;
        for (int x = 0; x < w; ++x) {
            const size_t off = (static_cast<size_t>(y) * w + x) * 4;
            // Rich deterministic per-row + per-column content simulating text lines & graphics
            const uint8_t r = static_cast<uint8_t>((y * 7 + x * 3 + lineBand * 41) & 0xFF);
            const uint8_t g = static_cast<uint8_t>((y * 13 + (x / 4) * 19 + ((y % 18 < 10 && x % 9 < 5) ? 90 : 0)) & 0xFF);
            const uint8_t b = static_cast<uint8_t>((y * 5 + x * 11 + lineBand * 29) & 0xFF);
            buf[off + 0] = b;
            buf[off + 1] = g;
            buf[off + 2] = r;
            buf[off + 3] = 255;
        }
    }
    return buf;
}

std::vector<uint8_t> SliceDocFrame(const std::vector<uint8_t>& doc, int w, int yOffset, int viewH) {
    const size_t stride = static_cast<size_t>(w) * 4;
    std::vector<uint8_t> frame(stride * viewH);
    std::memcpy(frame.data(), doc.data() + static_cast<size_t>(yOffset) * stride, stride * viewH);
    return frame;
}

void TestScrollStitcherBasicAndSticky() {
    // 1. Standard multi-frame document stitching with varied scroll steps
    const int w = 240;
    const int docH = 600;
    const int viewH = 200;
    const auto doc = MakeTexturedDoc(w, docH);

    ImageStitcher stitcher;
    EXPECT(stitcher.Begin(w, viewH, SliceDocFrame(doc, w, 0, viewH)));
    EXPECT(stitcher.CurrentTotalHeight() == viewH);

    const int offsets[] = {75, 180, 290, 400};
    int prevOff = 0;
    for (int off : offsets) {
        const StitchResult r = stitcher.AppendFrame(SliceDocFrame(doc, w, off, viewH));
        EXPECT(r.status == StitchStatus::Appended);
        EXPECT(r.addedRows == (off - prevOff));
        prevOff = off;
    }
    EXPECT(stitcher.CurrentTotalHeight() == docH);

    // Reaching bottom: identical frame returns NoChange
    const StitchResult sameRes = stitcher.AppendFrame(SliceDocFrame(doc, w, 400, viewH));
    EXPECT(sameRes.status == StitchStatus::NoChange);
    EXPECT(stitcher.CurrentTotalHeight() == docH);

    RenderedSelection stitched{};
    EXPECT(stitcher.BuildFinalImage(stitched));
    EXPECT(stitched.width == w && stitched.height == docH);
    EXPECT(std::memcmp(stitched.pixels.data(), doc.data(), doc.size()) == 0);

    // Verify in-memory PNG encoding on stitched long image
    std::vector<uint8_t> png;
    EXPECT(ImageExporter::EncodeToPngBytes(stitched, png));
    EXPECT(png.size() > 100 && png[0] == 0x89 && png[1] == 'P');

    // 2. Sticky top header (36px) + sticky bottom footer (28px) + moving right scrollbar thumb (14px)
    const int sw = 260;
    const int sViewH = 240;
    const int topH = 36;
    const int botH = 28;
    const int bodyViewH = sViewH - topH - botH; // 176
    const auto bodyDoc = MakeTexturedDoc(sw, 450);

    auto makeStickyFrame = [&](int bodyOffset, int thumbY) {
        std::vector<uint8_t> f(static_cast<size_t>(sw) * 4 * sViewH, 0);
        // Constant top sticky navbar
        for (int y = 0; y < topH; ++y) {
            for (int x = 0; x < sw; ++x) {
                const size_t o = (static_cast<size_t>(y) * sw + x) * 4;
                f[o + 0] = 60; f[o + 1] = 50; f[o + 2] = 40; f[o + 3] = 255;
            }
        }
        // Scrolling middle body
        const size_t stride = static_cast<size_t>(sw) * 4;
        std::memcpy(
            f.data() + static_cast<size_t>(topH) * stride,
            bodyDoc.data() + static_cast<size_t>(bodyOffset) * stride,
            static_cast<size_t>(bodyViewH) * stride);
        // Constant bottom sticky footer
        for (int y = sViewH - botH; y < sViewH; ++y) {
            for (int x = 0; x < sw; ++x) {
                const size_t o = (static_cast<size_t>(y) * sw + x) * 4;
                f[o + 0] = 30; f[o + 1] = 80; f[o + 2] = 30; f[o + 3] = 255;
            }
        }
        // Moving scrollbar thumb on rightmost 14px (moves independently of body)
        for (int y = topH; y < sViewH - botH; ++y) {
            for (int x = sw - 14; x < sw; ++x) {
                const size_t o = (static_cast<size_t>(y) * sw + x) * 4;
                const bool inThumb = (y >= thumbY && y < thumbY + 34);
                const uint8_t v = inThumb ? 180 : 240;
                f[o + 0] = v; f[o + 1] = v; f[o + 2] = v; f[o + 3] = 255;
            }
        }
        return f;
    };

    ImageStitcher stickyStitcher;
    EXPECT(stickyStitcher.Begin(sw, sViewH, makeStickyFrame(0, 44)));

    const StitchResult sr1 = stickyStitcher.AppendFrame(makeStickyFrame(64, 88));
    EXPECT(sr1.status == StitchStatus::Appended);
    EXPECT(sr1.addedRows == 64);

    const StitchResult sr2 = stickyStitcher.AppendFrame(makeStickyFrame(134, 130));
    EXPECT(sr2.status == StitchStatus::Appended);
    EXPECT(sr2.addedRows == 70);

    // Expected total height: 36 (header once) + (176 + 64 + 70) body + 28 (footer once) = 374
    EXPECT(stickyStitcher.CurrentTotalHeight() == topH + bodyViewH + 64 + 70 + botH);

    RenderedSelection stickyOut{};
    EXPECT(stickyStitcher.BuildFinalImage(stickyOut));
    EXPECT(stickyOut.height == 374);
    // Top row is sticky navbar (R=40, G=50, B=60)
    EXPECT(stickyOut.pixels[0] == 60 && stickyOut.pixels[1] == 50 && stickyOut.pixels[2] == 40);
    // Bottom row is sticky footer (R=30, G=80, B=30)
    const size_t lastRowOff = static_cast<size_t>(stickyOut.height - 1) * stickyOut.stride;
    EXPECT(stickyOut.pixels[lastRowOff + 0] == 30 && stickyOut.pixels[lastRowOff + 1] == 80 && stickyOut.pixels[lastRowOff + 2] == 30);

    // 3. Overlap lost rejection (unrelated inverted frame should NOT corrupt stitched height)
    std::vector<uint8_t> unrelated(static_cast<size_t>(sw) * 4 * sViewH, 15);
    for (size_t i = 0; i < unrelated.size(); i += 4) unrelated[i + 3] = 255;
    const StitchResult badRes = stickyStitcher.AppendFrame(unrelated);
    EXPECT(badRes.status == StitchStatus::OverlapLost);
    EXPECT(stickyStitcher.CurrentTotalHeight() == 374);

    // 4. Gemini-style layout: static left sidebar (with bottom profile badge) + top titlebar
    //    + right scrolling content + floating centered bottom input box with scrolling text peeking left/right!
    const int gw = 440;
    const int gViewH = 360;
    const int sidebarW = 120;
    const int titleH = 30;
    const int cardTop = 275;
    const int cardBot = 345;
    const int cardLeft = 180;
    const int cardRight = 380;
    const auto gDoc = MakeTexturedDoc(gw, 800);

    auto makeGeminiFrame = [&](int scrollY) {
        std::vector<uint8_t> f(static_cast<size_t>(gw) * 4 * gViewH, 0);
        const size_t stride = static_cast<size_t>(gw) * 4;
        // Start with scrolling main content
        std::memcpy(f.data(), gDoc.data() + static_cast<size_t>(scrollY) * stride, stride * gViewH);

        // Static left sidebar (x < sidebarW), distinct bottom profile bar at y >= gViewH - 28
        for (int y = 0; y < gViewH; ++y) {
            for (int x = 0; x < sidebarW; ++x) {
                const size_t o = (static_cast<size_t>(y) * gw + x) * 4;
                if (y >= gViewH - 28) {
                    // Bottom-left "yi tang" profile badge (distinctive bright blue-purple)
                    f[o + 0] = 220; f[o + 1] = 80; f[o + 2] = 60; f[o + 3] = 255;
                } else {
                    const uint8_t stripe = ((y / 22) % 2 == 0) ? 245 : 230;
                    f[o + 0] = stripe; f[o + 1] = stripe; f[o + 2] = stripe; f[o + 3] = 255;
                }
            }
        }
        // Static top titlebar (y < titleH)
        for (int y = 0; y < titleH; ++y) {
            for (int x = 0; x < gw; ++x) {
                const size_t o = (static_cast<size_t>(y) * gw + x) * 4;
                f[o + 0] = 250; f[o + 1] = 250; f[o + 2] = 250; f[o + 3] = 255;
            }
        }
        // Floating centered bottom input card ("问问 Gemini") — scrolling text STILL peeks at [120..180] and [380..440]!
        for (int y = cardTop; y < cardBot; ++y) {
            for (int x = cardLeft; x < cardRight; ++x) {
                const size_t o = (static_cast<size_t>(y) * gw + x) * 4;
                const bool isBorderOrText =
                    (y <= cardTop + 2 || y >= cardBot - 3 ||
                     (y >= cardTop + 14 && y <= cardTop + 22 && x >= cardLeft + 16 && x <= cardLeft + 110) ||
                     (y >= cardBot - 22 && y <= cardBot - 14 && x >= cardLeft + 16 && x <= cardRight - 16));
                if (isBorderOrText) {
                    f[o + 0] = 40; f[o + 1] = 40; f[o + 2] = 40; f[o + 3] = 255;
                } else {
                    f[o + 0] = 255; f[o + 1] = 255; f[o + 2] = 255; f[o + 3] = 255;
                }
            }
        }
        return f;
    };

    ImageStitcher gStitcher;
    EXPECT(gStitcher.Begin(gw, gViewH, makeGeminiFrame(0)));

    const int gSteps[] = {75, 155, 225, 310};
    int gPrev = 0;
    for (int sy : gSteps) {
        const StitchResult gr = gStitcher.AppendFrame(makeGeminiFrame(sy));
        EXPECT(gr.status == StitchStatus::Appended);
        EXPECT(gr.addedRows == (sy - gPrev));
        gPrev = sy;
    }

    RenderedSelection gOut{};
    EXPECT(gStitcher.BuildFinalImage(gOut));
    EXPECT(gOut.height == gViewH + 310); // 670

    // Verify Frame 0's floating card position (y = 310, x = 280) was COMPLETELY OVERWRITTEN by true scrolling content!
    const size_t midCardOff = (static_cast<size_t>(310) * gw + 280) * 4;
    EXPECT(gOut.pixels[midCardOff + 0] == gDoc[midCardOff + 0]);
    EXPECT(gOut.pixels[midCardOff + 1] == gDoc[midCardOff + 1]);
    EXPECT(gOut.pixels[midCardOff + 2] == gDoc[midCardOff + 2]);

    // Verify floating card appears ONCE at the final bottom (y = 310 + cardTop + 18 = 603, x = 210 -> dark text row)
    const size_t finalCardOff = (static_cast<size_t>(310 + cardTop + 18) * gw + 210) * 4;
    EXPECT(gOut.pixels[finalCardOff + 0] == 40 && gOut.pixels[finalCardOff + 2] == 40);

    // Verify bottom-left profile badge was NOT duplicated at Frame 0's bottom (y = 345, x = 40)
    const size_t oldBadgeOff = (static_cast<size_t>(345) * gw + 40) * 4;
    EXPECT(!(gOut.pixels[oldBadgeOff + 0] == 220 && gOut.pixels[oldBadgeOff + 1] == 80 && gOut.pixels[oldBadgeOff + 2] == 60));

    // Verify bottom-left profile badge appears ONCE at the very bottom (y = gOut.height - 10, x = 40)
    const size_t finalBadgeOff = (static_cast<size_t>(gOut.height - 10) * gw + 40) * 4;
    EXPECT(gOut.pixels[finalBadgeOff + 0] == 220 && gOut.pixels[finalBadgeOff + 1] == 80 && gOut.pixels[finalBadgeOff + 2] == 60);
}

void DrawQrMatrix(
    std::vector<uint8_t>& bgra,
    int imgW,
    int imgH,
    const char* const* rows,
    int matSize,
    int dstX,
    int dstY,
    int modulePx,
    uint8_t fgR, uint8_t fgG, uint8_t fgB,
    uint8_t bgR, uint8_t bgG, uint8_t bgB,
    bool mirrorX = false) {
    for (int my = 0; my < matSize; ++my) {
        for (int mx = 0; mx < matSize; ++mx) {
            const int srcX = mirrorX ? (matSize - 1 - mx) : mx;
            const bool dark = (rows[my][srcX] == '#');
            const uint8_t r = dark ? fgR : bgR;
            const uint8_t g = dark ? fgG : bgG;
            const uint8_t b = dark ? fgB : bgB;
            for (int dy = 0; dy < modulePx; ++dy) {
                const int py = dstY + my * modulePx + dy;
                if (py < 0 || py >= imgH) continue;
                for (int dx = 0; dx < modulePx; ++dx) {
                    const int px = dstX + mx * modulePx + dx;
                    if (px < 0 || px >= imgW) continue;
                    const size_t off = (static_cast<size_t>(py) * imgW + px) * 4;
                    bgra[off + 0] = b;
                    bgra[off + 1] = g;
                    bgra[off + 2] = r;
                    bgra[off + 3] = 255;
                }
            }
        }
    }
}

std::vector<uint8_t> MakeSolidBgra(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < buf.size(); i += 4) {
        buf[i + 0] = b;
        buf[i + 1] = g;
        buf[i + 2] = r;
        buf[i + 3] = 255;
    }
    return buf;
}

void TestQrDecoder() {
    static constexpr const char* kUrlQr[33] = {
        "#######.#.##.#..##.##..#..#######",
        "#.....#.#.####..#.#....##.#.....#",
        "#.###.#...###....#.#....#.#.###.#",
        "#.###.#.#.....#.#...#.#.#.#.###.#",
        "#.###.#..####.#..#..#.#.#.#.###.#",
        "#.....#...#..#...#.####...#.....#",
        "#######.#.#.#.#.#.#.#.#.#.#######",
        "........#####....#..#...#........",
        "#.##.###..###.#.####.####.#..#.##",
        ".#.##.....#...###.####.#..##.####",
        "#######.#..#..#.##..#..#...###.##",
        ".##..#..##..###...###.#..###.#...",
        "#.##.##.###.#..#..#..#.###.#.#.#.",
        "...#.#..#.#.#...#.#..#..##.#.#.#.",
        "###..##..###...###...#..#.##..#..",
        "...###.##..#....#..###.####.#.#..",
        "##.#######.#.#.#.#######.##.#.#..",
        "#.#.#...#..#.#.#.#.########.##.##",
        ".####.#.#..#..####..#.#.##.##.##.",
        "...#......#..##.#..#.#.####.#...#",
        "##...####.###..#..#.#...#....##..",
        "######....##.#.#..#..#...###..#.#",
        "...#..###.....#.#.#..#.#.###.####",
        ".##..#...##...#.#..#....#.#....##",
        "#..##.###...##.#.#....#.######.##",
        "........#..#...###.##...#...##.#.",
        "#######.#.###.#....##.###.#.#....",
        "#.....#.####.#.#....#####...#####",
        "#.###.#..#.##.#..#.##..######.#.#",
        "#.###.#.#.....#..#####.#...#...##",
        "#.###.#.###........#..#...##.##..",
        "#.....#..###.#.###.#..#.#.####..#",
        "#######.#.#..######..#.#..#.###..",
    };

    static constexpr const char* kZhQr[29] = {
        "#######....#..#..#.##.#######",
        "#.....#.#.##.#......#.#.....#",
        "#.###.#....#...#.#.#..#.###.#",
        "#.###.#......#..#..#..#.###.#",
        "#.###.#.#.##.#..#..#..#.###.#",
        "#.....#..#.#..#####...#.....#",
        "#######.#.#.#.#.#.#.#.#######",
        ".........#..#..#...##........",
        "#.#.#.#..#..#...##.##...#..#.",
        "##.###..##..##.###.#..#....##",
        "......##.####.####.#####.###.",
        "..####.##.##.##.#.#..#.#.###.",
        "#..##.#..#....######.###....#",
        "...#.#.#..###.##.#.........##",
        "###...##.#.#.#....###.#####..",
        "######.........##..##.#..##..",
        "#....##.#.###.....#.####.#.#.",
        "...#...#..####.#.#..###...#.#",
        "#..#..#.#..#..##..####...##..",
        ".##.##.###.####.#.##.####.##.",
        "#.#.#.#.#.#...####..#####..##",
        "........###.#.#..#.##...#.###",
        "#######..###.#.###.##.#.##.#.",
        "#.....#..#..#..#...##...###..",
        "#.###.#.##..#..####.######..#",
        "#.###.#....#.#..####...#..###",
        "#.###.#.##..####....#..##.#.#",
        "#.....#..#....#...#.####.###.",
        "#######.##..#..##.######..###",
    };

    const std::wstring kExpectedUrl = L"https://github.com/DarkFlameMaster219/JustSnip";
    const std::wstring kExpectedZh = L"你好，JustSnip 二维码测试";

    // 1. IsWebUrl safety checks
    EXPECT(QrDecoder::IsWebUrl(L"https://example.com"));
    EXPECT(QrDecoder::IsWebUrl(L"  HTTPS://github.com/DarkFlameMaster219/JustSnip  "));
    EXPECT(QrDecoder::IsWebUrl(L"http://localhost:8080/test?a=1"));
    EXPECT(!QrDecoder::IsWebUrl(L"javascript:alert(1)"));
    EXPECT(!QrDecoder::IsWebUrl(L"file:///C:/Windows/win.ini"));
    EXPECT(!QrDecoder::IsWebUrl(L"cmd:/c calc"));
    EXPECT(!QrDecoder::IsWebUrl(L"ms-msdt:/id PCWDiagnostic"));
    EXPECT(!QrDecoder::IsWebUrl(L"https://example.com/has space"));
    EXPECT(!QrDecoder::IsWebUrl(L"https://"));
    EXPECT(!QrDecoder::IsWebUrl(L"https:///nohost"));
    EXPECT(!QrDecoder::IsWebUrl(L"plain text hello"));

    std::vector<QrCodeItem> items;

    // 2. Standard white-bg URL QR code
    {
        const int mod = 6, pad = 24, sz = 33 * mod + pad * 2;
        auto img = MakeSolidBgra(sz, sz, 255, 255, 255);
        DrawQrMatrix(img, sz, sz, kUrlQr, 33, pad, pad, mod, 0, 0, 0, 255, 255, 255);
        EXPECT(QrDecoder::DecodeBgra(img, sz, sz, items));
        EXPECT(items.size() == 1);
        EXPECT(items[0].text == kExpectedUrl);
        EXPECT(items[0].isUrl);
    }

    // 3. Chinese UTF-8 QR code
    {
        const int mod = 6, pad = 24, sz = 29 * mod + pad * 2;
        auto img = MakeSolidBgra(sz, sz, 255, 255, 255);
        DrawQrMatrix(img, sz, sz, kZhQr, 29, pad, pad, mod, 0, 0, 0, 255, 255, 255);
        EXPECT(QrDecoder::DecodeBgra(img, sz, sz, items));
        EXPECT(items.size() == 1);
        EXPECT(items[0].text == kExpectedZh);
        EXPECT(!items[0].isUrl);
    }

    // 4. Tight-cropped 0px quiet zone QR code
    {
        const int mod = 6, sz = 33 * mod;
        auto img = MakeSolidBgra(sz, sz, 255, 255, 255);
        DrawQrMatrix(img, sz, sz, kUrlQr, 33, 0, 0, mod, 0, 0, 0, 255, 255, 255);
        EXPECT(QrDecoder::DecodeBgra(img, sz, sz, items));
        EXPECT(items.size() == 1 && items[0].text == kExpectedUrl);
    }

    // 5. Dark-mode inverted QR code (white modules on #181A1F background)
    {
        const int mod = 6, pad = 20, sz = 33 * mod + pad * 2;
        auto img = MakeSolidBgra(sz, sz, 0x18, 0x1A, 0x1F);
        DrawQrMatrix(img, sz, sz, kUrlQr, 33, pad, pad, mod, 255, 255, 255, 0x18, 0x1A, 0x1F);
        EXPECT(QrDecoder::DecodeBgra(img, sz, sz, items));
        EXPECT(items.size() == 1 && items[0].text == kExpectedUrl);
    }

    // 6. Mixed dark-bg window with small low-contrast gray-on-white QR card (adaptive threshold pass)
    {
        const int w = 520, h = 380;
        auto img = MakeSolidBgra(w, h, 24, 26, 32);
        const int mod = 4, cardPad = 12, qrPx = 29 * mod;
        const int cx = 310, cy = 190;
        for (int y = cy - cardPad; y < cy + qrPx + cardPad; ++y) {
            for (int x = cx - cardPad; x < cx + qrPx + cardPad; ++x) {
                const size_t off = (static_cast<size_t>(y) * w + x) * 4;
                img[off + 0] = 242; img[off + 1] = 242; img[off + 2] = 242; img[off + 3] = 255;
            }
        }
        DrawQrMatrix(img, w, h, kZhQr, 29, cx, cy, mod, 115, 115, 115, 242, 242, 242);
        EXPECT(QrDecoder::DecodeBgra(img, w, h, items));
        EXPECT(items.size() == 1 && items[0].text == kExpectedZh);
    }

    // 7. Tiny 2px-per-module QR code (2x bilinear upscale pass)
    {
        const int mod = 2, pad = 8, sz = 33 * mod + pad * 2;
        auto img = MakeSolidBgra(sz, sz, 255, 255, 255);
        DrawQrMatrix(img, sz, sz, kUrlQr, 33, pad, pad, mod, 0, 0, 0, 255, 255, 255);
        EXPECT(QrDecoder::DecodeBgra(img, sz, sz, items));
        EXPECT(items.size() == 1 && items[0].text == kExpectedUrl);
    }

    // 8. Horizontally mirrored QR code (quirc_flip retry)
    {
        const int mod = 6, pad = 20, sz = 33 * mod + pad * 2;
        auto img = MakeSolidBgra(sz, sz, 255, 255, 255);
        DrawQrMatrix(img, sz, sz, kUrlQr, 33, pad, pad, mod, 0, 0, 0, 255, 255, 255, true);
        EXPECT(QrDecoder::DecodeBgra(img, sz, sz, items));
        EXPECT(items.size() == 1 && items[0].text == kExpectedUrl);
    }

    // 9. Multi-QR image side-by-side returns 2 unique items; duplicate QR collapses to 1
    {
        const int mod = 6, w = 520, h = 260;
        auto img = MakeSolidBgra(w, h, 255, 255, 255);
        DrawQrMatrix(img, w, h, kUrlQr, 33, 24, 30, mod, 0, 0, 0, 255, 255, 255);
        DrawQrMatrix(img, w, h, kZhQr, 29, 280, 42, mod, 0, 0, 0, 255, 255, 255);
        EXPECT(QrDecoder::DecodeBgra(img, w, h, items));
        EXPECT(items.size() == 2);
        bool sawUrl = false, sawZh = false;
        for (const auto& it : items) {
            if (it.text == kExpectedUrl && it.isUrl) sawUrl = true;
            if (it.text == kExpectedZh && !it.isUrl) sawZh = true;
        }
        EXPECT(sawUrl && sawZh);

        auto dupImg = MakeSolidBgra(w, h, 255, 255, 255);
        DrawQrMatrix(dupImg, w, h, kUrlQr, 33, 24, 30, mod, 0, 0, 0, 255, 255, 255);
        DrawQrMatrix(dupImg, w, h, kUrlQr, 33, 270, 30, mod, 0, 0, 0, 255, 255, 255);
        EXPECT(QrDecoder::DecodeBgra(dupImg, w, h, items));
        EXPECT(items.size() == 1 && items[0].text == kExpectedUrl);
    }

    // 10. Non-QR solid and noisy images return false cleanly
    {
        auto solid = MakeSolidBgra(180, 180, 240, 240, 240);
        EXPECT(!QrDecoder::DecodeBgra(solid, 180, 180, items));
        EXPECT(items.empty());

        std::vector<uint8_t> noise(180 * 180 * 4);
        uint32_t seed = 123456789u;
        for (size_t i = 0; i < noise.size(); i += 4) {
            seed = seed * 1664525u + 1013904223u;
            const uint8_t v = static_cast<uint8_t>(seed >> 24);
            noise[i + 0] = v; noise[i + 1] = v; noise[i + 2] = v; noise[i + 3] = 255;
        }
        EXPECT(!QrDecoder::DecodeBgra(noise, 180, 180, items));
        EXPECT(items.empty());
    }
}

} // namespace

int main() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    TestWindowDetector();
    TestMosaicAndPixelSampling();
    TestAnnotationManagerUndoRedo();
    TestArrowGeometryAndImageExport();
    TestOcrTextNormalizer();
    TestScrollStitcherBasicAndSticky();
    TestQrDecoder();

    if (SUCCEEDED(hr)) {
        CoUninitialize();
    }

    if (g_failures == 0) {
        std::cout << "[PASS] All JustSnip unit tests passed!\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " assertion(s) failed.\n";
    return 1;
}

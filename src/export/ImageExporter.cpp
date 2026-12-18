#include "export/ImageExporter.h"
#include "annotation/AnnotationRenderer.h"

#include <d2d1.h>
#include <dwrite.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace justsnip {

using Microsoft::WRL::ComPtr;

namespace {

std::wstring BuildDefaultFileName() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[64]{};
    std::swprintf(
        buf, std::size(buf),
        L"JustSnip_%04u%02u%02u_%02u%02u%02u.png",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

GUID ContainerGuidForFormat(ImageFileFormat fmt) {
    switch (fmt) {
        case ImageFileFormat::Jpeg: return GUID_ContainerFormatJpeg;
        case ImageFileFormat::Bmp:  return GUID_ContainerFormatBmp;
        default:                    return GUID_ContainerFormatPng;
    }
}

bool EncodeImageToStream(
    IWICImagingFactory* wic,
    const RenderedSelection& image,
    IStream* stream,
    ImageFileFormat format) {
    if (!wic || !stream || !image.IsValid()) {
        return false;
    }

    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(wic->CreateEncoder(ContainerGuidForFormat(format), nullptr, &encoder))) {
        return false;
    }
    if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) {
        return false;
    }

    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frame, &props))) {
        return false;
    }

    if (format == ImageFileFormat::Jpeg && props) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT var{};
        VariantInit(&var);
        var.vt = VT_R4;
        var.fltVal = 0.94f;
        props->Write(1, &opt, &var);
    }

    if (FAILED(frame->Initialize(props.Get()))) {
        return false;
    }
    if (FAILED(frame->SetSize(static_cast<UINT>(image.width), static_cast<UINT>(image.height)))) {
        return false;
    }

    WICPixelFormatGUID pixelFmt = (format == ImageFileFormat::Png)
        ? GUID_WICPixelFormat32bppBGRA
        : GUID_WICPixelFormat24bppBGR;

    if (FAILED(frame->SetPixelFormat(&pixelFmt))) {
        return false;
    }

    if (IsEqualGUID(pixelFmt, GUID_WICPixelFormat32bppBGRA) ||
        IsEqualGUID(pixelFmt, GUID_WICPixelFormat32bppBGR)) {
        if (FAILED(frame->WritePixels(
                static_cast<UINT>(image.height),
                static_cast<UINT>(image.stride),
                static_cast<UINT>(image.pixels.size()),
                const_cast<BYTE*>(image.pixels.data())))) {
            return false;
        }
    } else {
        // Convert BGRA -> 24-bit BGR for JPEG/BMP encoders
        const int bgrStride = ((image.width * 3) + 3) & ~3;
        std::vector<uint8_t> bgr(static_cast<size_t>(bgrStride) * image.height, 0);
        for (int y = 0; y < image.height; ++y) {
            const uint8_t* srcRow = image.pixels.data() + static_cast<size_t>(y) * image.stride;
            uint8_t* dstRow = bgr.data() + static_cast<size_t>(y) * bgrStride;
            for (int x = 0; x < image.width; ++x) {
                dstRow[x * 3 + 0] = srcRow[x * 4 + 0];
                dstRow[x * 3 + 1] = srcRow[x * 4 + 1];
                dstRow[x * 3 + 2] = srcRow[x * 4 + 2];
            }
        }
        if (FAILED(frame->WritePixels(
                static_cast<UINT>(image.height),
                static_cast<UINT>(bgrStride),
                static_cast<UINT>(bgr.size()),
                bgr.data()))) {
            return false;
        }
    }

    if (FAILED(frame->Commit())) return false;
    if (FAILED(encoder->Commit())) return false;
    return true;
}

} // namespace

bool ImageExporter::RenderSelection(
    const CapturedFrame& frame,
    const std::vector<Annotation>& annotations,
    const RECT& selectionRect,
    RenderedSelection& outRendered) {
    outRendered = {};
    if (!frame.IsValid()) {
        return false;
    }

    const int left = std::clamp<int>(selectionRect.left, 0, frame.width);
    const int top = std::clamp<int>(selectionRect.top, 0, frame.height);
    const int right = std::clamp<int>(selectionRect.right, left, frame.width);
    const int bottom = std::clamp<int>(selectionRect.bottom, top, frame.height);
    const int w = right - left;
    const int h = bottom - top;
    if (w <= 0 || h <= 0) {
        return false;
    }

    // Fast path when there are no annotations: direct memory crop
    if (annotations.empty()) {
        outRendered.width = w;
        outRendered.height = h;
        outRendered.stride = w * 4;
        outRendered.pixels.resize(static_cast<size_t>(outRendered.stride) * h);
        for (int y = 0; y < h; ++y) {
            const uint8_t* src = frame.pixels.data() +
                static_cast<size_t>(top + y) * frame.stride + static_cast<size_t>(left) * 4;
            uint8_t* dst = outRendered.pixels.data() + static_cast<size_t>(y) * outRendered.stride;
            std::memcpy(dst, src, static_cast<size_t>(outRendered.stride));
        }
        return true;
    }

    // Offscreen Direct2D WIC Bitmap compositor for pixel-exact vector annotations
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        return false;
    }

    ComPtr<IWICBitmap> wicBitmap;
    if (FAILED(wic->CreateBitmap(
            static_cast<UINT>(w),
            static_cast<UINT>(h),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapCacheOnLoad,
            &wicBitmap))) {
        return false;
    }

    ComPtr<ID2D1Factory> d2dFactory;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory.GetAddressOf()))) {
        return false;
    }
    ComPtr<IDWriteFactory> dwriteFactory;
    if (FAILED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwriteFactory.GetAddressOf())))) {
        return false;
    }

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);

    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(d2dFactory->CreateWicBitmapRenderTarget(wicBitmap.Get(), rtProps, &rt))) {
        return false;
    }
    rt->SetDpi(96.0f, 96.0f);
    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    // Copy cropped base pixels into a D2D bitmap
    std::vector<uint8_t> cropBase(static_cast<size_t>(w) * 4 * h);
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = frame.pixels.data() +
            static_cast<size_t>(top + y) * frame.stride + static_cast<size_t>(left) * 4;
        std::memcpy(cropBase.data() + static_cast<size_t>(y) * w * 4, src, static_cast<size_t>(w) * 4);
    }

    D2D1_BITMAP_PROPERTIES bmpProps = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        96.0f,
        96.0f);
    ComPtr<ID2D1Bitmap> baseBmp;
    if (FAILED(rt->CreateBitmap(D2D1::SizeU(w, h), cropBase.data(), w * 4, bmpProps, &baseBmp))) {
        return false;
    }

    // Prepare mosaic brush only if at least one mosaic annotation is present
    ComPtr<ID2D1Bitmap> mosaicBmp;
    ComPtr<ID2D1BitmapBrush> mosaicBrush;
    const bool hasMosaic = std::any_of(annotations.begin(), annotations.end(), [](const Annotation& a) {
        return a.kind == AnnotationKind::Mosaic;
    });
    if (hasMosaic) {
        std::vector<uint8_t> mosaicFull;
        const std::vector<uint8_t>* mosaicSrc = &frame.mosaicPixels;
        if (mosaicSrc->empty()) {
            ScreenCapture::GenerateMosaicBuffer(frame.pixels, frame.width, frame.height, 12, mosaicFull);
            mosaicSrc = &mosaicFull;
        }
        std::vector<uint8_t> cropMosaic(static_cast<size_t>(w) * 4 * h);
        for (int y = 0; y < h; ++y) {
            const uint8_t* src = mosaicSrc->data() +
                static_cast<size_t>(top + y) * frame.stride + static_cast<size_t>(left) * 4;
            std::memcpy(cropMosaic.data() + static_cast<size_t>(y) * w * 4, src, static_cast<size_t>(w) * 4);
        }
        if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(w, h), cropMosaic.data(), w * 4, bmpProps, &mosaicBmp))) {
            if (SUCCEEDED(rt->CreateBitmapBrush(
                    mosaicBmp.Get(),
                    D2D1::BitmapBrushProperties(
                        D2D1_EXTEND_MODE_CLAMP,
                        D2D1_EXTEND_MODE_CLAMP,
                        D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR),
                    &mosaicBrush))) {
                // Align mosaic brush with overlay coordinates before the RT translation
                mosaicBrush->SetTransform(D2D1::Matrix3x2F::Translation(
                    static_cast<float>(left), static_cast<float>(top)));
            }
        }
    }

    rt->BeginDraw();
    rt->DrawBitmap(baseBmp.Get(), D2D1::RectF(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)));
    rt->SetTransform(D2D1::Matrix3x2F::Translation(-static_cast<float>(left), -static_cast<float>(top)));
    AnnotationRenderer::DrawAnnotations(
        rt.Get(),
        d2dFactory.Get(),
        dwriteFactory.Get(),
        mosaicBrush.Get(),
        annotations,
        nullptr);
    if (FAILED(rt->EndDraw())) {
        return false;
    }

    outRendered.width = w;
    outRendered.height = h;
    outRendered.stride = w * 4;
    outRendered.pixels.resize(static_cast<size_t>(outRendered.stride) * h);
    WICRect lockRect{0, 0, w, h};
    if (FAILED(wicBitmap->CopyPixels(
            &lockRect,
            static_cast<UINT>(outRendered.stride),
            static_cast<UINT>(outRendered.pixels.size()),
            outRendered.pixels.data()))) {
        outRendered = {};
        return false;
    }

    // Ensure opaque alpha for universal compatibility
    uint32_t* px = reinterpret_cast<uint32_t*>(outRendered.pixels.data());
    const size_t count = static_cast<size_t>(w) * h;
    for (size_t i = 0; i < count; ++i) {
        px[i] |= 0xFF000000u;
    }

    return true;
}

bool ImageExporter::EncodeToPngBytes(
    const RenderedSelection& image,
    std::vector<uint8_t>& outPngBytes) {
    outPngBytes.clear();
    if (!image.IsValid()) {
        return false;
    }

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        return false;
    }

    ComPtr<IStream> memStream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &memStream))) {
        return false;
    }

    if (!EncodeImageToStream(wic.Get(), image, memStream.Get(), ImageFileFormat::Png)) {
        return false;
    }

    HGLOBAL hMem = nullptr;
    if (FAILED(GetHGlobalFromStream(memStream.Get(), &hMem)) || !hMem) {
        return false;
    }

    STATSTG stat{};
    if (FAILED(memStream->Stat(&stat, STATFLAG_NONAME))) {
        return false;
    }
    const size_t byteLen = static_cast<size_t>(stat.cbSize.QuadPart);
    if (byteLen == 0) {
        return false;
    }

    void* ptr = GlobalLock(hMem);
    if (!ptr) {
        return false;
    }
    outPngBytes.resize(byteLen);
    std::memcpy(outPngBytes.data(), ptr, byteLen);
    GlobalUnlock(hMem);
    return true;
}

bool ImageExporter::BuildDibBytes(
    const RenderedSelection& image,
    std::vector<uint8_t>& outDibBytes) {
    outDibBytes.clear();
    if (!image.IsValid()) {
        return false;
    }

    const size_t headerSize = sizeof(BITMAPINFOHEADER);
    const size_t pixelBytes = static_cast<size_t>(image.stride) * image.height;
    outDibBytes.resize(headerSize + pixelBytes);

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = image.width;
    bih.biHeight = image.height; // Bottom-up DIB for maximum universal app paste compatibility
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(pixelBytes);
    std::memcpy(outDibBytes.data(), &bih, headerSize);

    uint8_t* dstBase = outDibBytes.data() + headerSize;
    for (int y = 0; y < image.height; ++y) {
        const uint8_t* srcRow = image.pixels.data() +
            static_cast<size_t>(image.height - 1 - y) * image.stride;
        uint8_t* dstRow = dstBase + static_cast<size_t>(y) * image.stride;
        std::memcpy(dstRow, srcRow, static_cast<size_t>(image.stride));
    }
    return true;
}

bool ImageExporter::CopyToClipboard(HWND ownerWindow, const RenderedSelection& image) {
    if (!image.IsValid()) {
        return false;
    }

    std::vector<uint8_t> dibBytes;
    if (!BuildDibBytes(image, dibBytes)) {
        return false;
    }

    std::vector<uint8_t> pngBytes;
    const bool hasPng = EncodeToPngBytes(image, pngBytes);

    if (!OpenClipboard(ownerWindow)) {
        return false;
    }
    EmptyClipboard();

    bool anyOk = false;

    // 1. Standard CF_DIB (WeChat, QQ, Office, Paint, etc.)
    HGLOBAL hDib = GlobalAlloc(GMEM_MOVEABLE, dibBytes.size());
    if (hDib) {
        void* dst = GlobalLock(hDib);
        if (dst) {
            std::memcpy(dst, dibBytes.data(), dibBytes.size());
            GlobalUnlock(hDib);
            if (SetClipboardData(CF_DIB, hDib)) {
                anyOk = true;
            } else {
                GlobalFree(hDib);
            }
        } else {
            GlobalFree(hDib);
        }
    }

    // 2. Registered "PNG" format (modern browsers, Feishu, Notion, VS Code, Electron apps)
    if (hasPng && !pngBytes.empty()) {
        const UINT cfPng = RegisterClipboardFormatW(L"PNG");
        if (cfPng != 0) {
            HGLOBAL hPng = GlobalAlloc(GMEM_MOVEABLE, pngBytes.size());
            if (hPng) {
                void* dst = GlobalLock(hPng);
                if (dst) {
                    std::memcpy(dst, pngBytes.data(), pngBytes.size());
                    GlobalUnlock(hPng);
                    if (SetClipboardData(cfPng, hPng)) {
                        anyOk = true;
                    } else {
                        GlobalFree(hPng);
                    }
                } else {
                    GlobalFree(hPng);
                }
            }
        }
    }

    CloseClipboard();
    return anyOk;
}

bool ImageExporter::SaveToPath(
    const RenderedSelection& image,
    const std::wstring& filePath,
    ImageFileFormat format) {
    if (!image.IsValid() || filePath.empty()) {
        return false;
    }

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        return false;
    }

    ComPtr<IWICStream> fileStream;
    if (FAILED(wic->CreateStream(&fileStream))) {
        return false;
    }
    if (FAILED(fileStream->InitializeFromFilename(filePath.c_str(), GENERIC_WRITE))) {
        return false;
    }

    return EncodeImageToStream(wic.Get(), image, fileStream.Get(), format);
}

bool ImageExporter::SaveWithDialog(HWND ownerWindow, const RenderedSelection& image) {
    if (!image.IsValid()) {
        return false;
    }

    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return false;
    }

    static constexpr COMDLG_FILTERSPEC kFilters[] = {
        {L"PNG 图片 (*.png)", L"*.png"},
        {L"JPEG 图片 (*.jpg)", L"*.jpg"},
        {L"BMP 位图 (*.bmp)", L"*.bmp"},
    };
    dlg->SetFileTypes(static_cast<UINT>(std::size(kFilters)), kFilters);
    dlg->SetFileTypeIndex(1);
    dlg->SetDefaultExtension(L"png");
    dlg->SetTitle(L"另存为截图 - JustSnip");

    const std::wstring defaultName = BuildDefaultFileName();
    dlg->SetFileName(defaultName.c_str());

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM);
    }

    if (FAILED(dlg->Show(ownerWindow))) {
        return false; // User cancelled
    }

    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item)) || !item) {
        return false;
    }

    PWSTR rawPath = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) || !rawPath) {
        return false;
    }
    std::wstring path(rawPath);
    CoTaskMemFree(rawPath);

    UINT typeIndex = 1;
    dlg->GetFileTypeIndex(&typeIndex);
    ImageFileFormat fmt = ImageFileFormat::Png;
    if (typeIndex == 2) fmt = ImageFileFormat::Jpeg;
    else if (typeIndex == 3) fmt = ImageFileFormat::Bmp;

    return SaveToPath(image, path, fmt);
}

} // namespace justsnip

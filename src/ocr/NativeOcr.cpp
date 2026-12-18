#include "ocr/NativeOcr.h"
#include "ocr/OcrTextNormalizer.h"

#include <windows.h>
#include <MemoryBuffer.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>

#include <algorithm>
#include <cstring>

namespace justsnip {

bool NativeOcr::RecognizeBgra(
    const std::vector<uint8_t>& bgraPixels,
    int width,
    int height,
    std::wstring& outText,
    std::wstring& outError) {
    outText.clear();
    outError.clear();

    if (width <= 0 || height <= 0 || bgraPixels.size() < static_cast<size_t>(width) * height * 4) {
        outError = L"无效的选区图像数据";
        return false;
    }

    try {
        // Initialize WinRT MTA on this background thread
        winrt::init_apartment(winrt::apartment_type::multi_threaded);

        using namespace winrt::Windows::Globalization;
        using namespace winrt::Windows::Graphics::Imaging;
        using namespace winrt::Windows::Media::Ocr;

        const uint32_t maxDim = OcrEngine::MaxImageDimension();
        if (static_cast<uint32_t>(width) > maxDim || static_cast<uint32_t>(height) > maxDim) {
            outError = L"选区尺寸超出 Windows OCR 最大限制，请缩小区域后重试";
            return false;
        }

        // Prefer user profile languages; fallback to Chinese Simplified / English / first installed pack
        OcrEngine engine = OcrEngine::TryCreateFromUserProfileLanguages();
        if (!engine) {
            auto langs = OcrEngine::AvailableRecognizerLanguages();
            for (const auto& lang : langs) {
                std::wstring tag(lang.LanguageTag().c_str());
                if (tag.rfind(L"zh", 0) == 0) {
                    engine = OcrEngine::TryCreateFromLanguage(lang);
                    if (engine) break;
                }
            }
            if (!engine && langs.Size() > 0) {
                engine = OcrEngine::TryCreateFromLanguage(langs.GetAt(0));
            }
        }

        if (!engine) {
            outError = L"系统尚未安装 Windows OCR 语言包（可在系统“时间和语言”中添加中文/英文包）";
            return false;
        }

        SoftwareBitmap bmp(BitmapPixelFormat::Bgra8, width, height, BitmapAlphaMode::Premultiplied);
        {
            BitmapBuffer buf = bmp.LockBuffer(BitmapBufferAccessMode::Write);
            auto ref = buf.CreateReference();
            auto byteAccess = ref.as<Windows::Foundation::IMemoryBufferByteAccess>();
            uint8_t* dstBytes = nullptr;
            uint32_t capacity = 0;
            winrt::check_hresult(byteAccess->GetBuffer(&dstBytes, &capacity));

            const BitmapPlaneDescription desc = buf.GetPlaneDescription(0);
            const int srcStride = width * 4;
            for (int y = 0; y < height; ++y) {
                std::memcpy(
                    dstBytes + desc.StartIndex + static_cast<size_t>(y) * desc.Stride,
                    bgraPixels.data() + static_cast<size_t>(y) * srcStride,
                    static_cast<size_t>(srcStride));
            }
        }

        OcrResult result = engine.RecognizeAsync(bmp).get();
        std::vector<std::wstring> rawLines;
        for (const auto& line : result.Lines()) {
            rawLines.emplace_back(line.Text().c_str());
        }

        outText = OcrTextNormalizer::JoinLines(rawLines);
        if (outText.empty()) {
            outError = L"未在选区中检测到可识别的文字";
            return false;
        }
        return true;
    } catch (const winrt::hresult_error& e) {
        outError = std::wstring(L"OCR 识别失败: ") + e.message().c_str();
        return false;
    } catch (...) {
        outError = L"OCR 识别过程出现异常";
        return false;
    }
}

} // namespace justsnip

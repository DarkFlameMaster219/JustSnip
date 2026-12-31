#include "qr/QrDecoder.h"
#include "quirc.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <memory>

namespace justsnip {

namespace {

struct QuircDeleter {
    void operator()(quirc* q) const {
        if (q) quirc_destroy(q);
    }
};

using QuircPtr = std::unique_ptr<quirc, QuircDeleter>;

std::wstring TrimWhitespace(const std::wstring& s) {
    const size_t first = s.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) {
        return L"";
    }
    const size_t last = s.find_last_not_of(L" \t\r\n");
    return s.substr(first, last - first + 1);
}

bool EqualsIgnoreCasePrefix(const std::wstring& text, const wchar_t* prefix, size_t prefixLen) {
    if (text.size() < prefixLen) {
        return false;
    }
    for (size_t i = 0; i < prefixLen; ++i) {
        if (std::towlower(text[i]) != prefix[i]) {
            return false;
        }
    }
    return true;
}

std::wstring MultiByteToWide(UINT codepage, DWORD flags, const char* bytes, int len) {
    if (len <= 0) return L"";
    const int needed = MultiByteToWideChar(codepage, flags, bytes, len, nullptr, 0);
    if (needed <= 0) return L"";
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(codepage, flags, bytes, len, out.data(), needed);
    return out;
}

std::wstring DecodePayloadToWide(const quirc_data& data) {
    if (data.payload_len <= 0) {
        return L"";
    }
    const char* raw = reinterpret_cast<const char*>(data.payload);
    const int len = data.payload_len;

    if (data.eci == QUIRC_ECI_SHIFT_JIS || data.data_type == QUIRC_DATA_TYPE_KANJI) {
        std::wstring sjis = MultiByteToWide(932, MB_ERR_INVALID_CHARS, raw, len);
        if (!sjis.empty()) {
            return sjis;
        }
    }

    // 1. Strict UTF-8 (covers ASCII, Chinese, emoji, URLs)
    std::wstring utf8 = MultiByteToWide(CP_UTF8, MB_ERR_INVALID_CHARS, raw, len);
    if (!utf8.empty()) {
        return utf8;
    }

    // 2. Legacy Chinese GBK fallback
    std::wstring gbk = MultiByteToWide(936, MB_ERR_INVALID_CHARS, raw, len);
    if (!gbk.empty()) {
        return gbk;
    }

    // 3. ISO-8859-1 fallback (lossless 1-byte -> Unicode codepoint)
    return MultiByteToWide(28591, 0, raw, len);
}

bool ContainsText(const std::vector<QrCodeItem>& items, const std::wstring& text) {
    for (const auto& item : items) {
        if (item.text == text) {
            return true;
        }
    }
    return false;
}

void RunQuircPass(
    const std::vector<uint8_t>& gray,
    int w,
    int h,
    int padPx,
    double scaleInv,
    int origW,
    int origH,
    std::vector<QrCodeItem>& outItems) {
    QuircPtr q(quirc_new());
    if (!q) return;

    const int paddedW = w + padPx * 2;
    const int paddedH = h + padPx * 2;
    if (quirc_resize(q.get(), paddedW, paddedH) < 0) {
        return;
    }

    int bufW = 0;
    int bufH = 0;
    uint8_t* dst = quirc_begin(q.get(), &bufW, &bufH);
    if (!dst || bufW != paddedW || bufH != paddedH) {
        return;
    }

    // Fill quiet zone border with pure white (255) so tight 0px crops still decode reliably.
    std::memset(dst, 255, static_cast<size_t>(paddedW) * paddedH);
    for (int y = 0; y < h; ++y) {
        std::memcpy(
            dst + static_cast<size_t>(y + padPx) * paddedW + padPx,
            gray.data() + static_cast<size_t>(y) * w,
            static_cast<size_t>(w));
    }

    quirc_end(q.get());

    const int count = quirc_count(q.get());
    if (count <= 0) {
        return;
    }

    auto code = std::make_unique<quirc_code>();
    auto data = std::make_unique<quirc_data>();

    for (int i = 0; i < count; ++i) {
        quirc_extract(q.get(), i, code.get());
        quirc_decode_error_t err = quirc_decode(code.get(), data.get());
        if (err != QUIRC_SUCCESS) {
            quirc_flip(code.get());
            err = quirc_decode(code.get(), data.get());
        }
        if (err != QUIRC_SUCCESS) {
            continue;
        }

        std::wstring text = DecodePayloadToWide(*data);
        if (text.empty() || ContainsText(outItems, text)) {
            continue;
        }

        QrCodeItem item{};
        item.text = std::move(text);
        item.isUrl = QrDecoder::IsWebUrl(item.text);
        item.version = data->version;
        item.eccLevel = data->ecc_level;
        for (int c = 0; c < 4; ++c) {
            const double ox = static_cast<double>(code->corners[c].x - padPx) * scaleInv;
            const double oy = static_cast<double>(code->corners[c].y - padPx) * scaleInv;
            item.corners[c].x = std::clamp(static_cast<LONG>(std::llround(ox)), 0L, static_cast<LONG>(origW));
            item.corners[c].y = std::clamp(static_cast<LONG>(std::llround(oy)), 0L, static_cast<LONG>(origH));
        }
        outItems.push_back(std::move(item));
    }
}

std::vector<uint8_t> InvertGray(const std::vector<uint8_t>& src) {
    std::vector<uint8_t> out(src.size());
    for (size_t i = 0; i < src.size(); ++i) {
        out[i] = static_cast<uint8_t>(255 - src[i]);
    }
    return out;
}

std::vector<uint8_t> AdaptiveThreshold(const std::vector<uint8_t>& gray, int w, int h, int radius, bool invert) {
    const int iw = w + 1;
    std::vector<uint64_t> sat(static_cast<size_t>(iw) * (h + 1), 0);

    for (int y = 0; y < h; ++y) {
        uint64_t rowSum = 0;
        const uint8_t* srcRow = gray.data() + static_cast<size_t>(y) * w;
        uint64_t* prevSatRow = sat.data() + static_cast<size_t>(y) * iw;
        uint64_t* currSatRow = sat.data() + static_cast<size_t>(y + 1) * iw;
        for (int x = 0; x < w; ++x) {
            rowSum += srcRow[x];
            currSatRow[x + 1] = prevSatRow[x + 1] + rowSum;
        }
    }

    std::vector<uint8_t> out(static_cast<size_t>(w) * h, 255);
    for (int y = 0; y < h; ++y) {
        const int y0 = std::max(0, y - radius);
        const int y1 = std::min(h, y + radius + 1);
        const uint64_t* r0 = sat.data() + static_cast<size_t>(y0) * iw;
        const uint64_t* r1 = sat.data() + static_cast<size_t>(y1) * iw;
        const uint8_t* srcRow = gray.data() + static_cast<size_t>(y) * w;
        uint8_t* dstRow = out.data() + static_cast<size_t>(y) * w;

        for (int x = 0; x < w; ++x) {
            const int x0 = std::max(0, x - radius);
            const int x1 = std::min(w, x + radius + 1);
            const uint64_t sum = r1[x1] - r0[x1] - r1[x0] + r0[x0];
            const uint64_t area = static_cast<uint64_t>(x1 - x0) * static_cast<uint64_t>(y1 - y0);
            const int localMean = static_cast<int>(sum / area);
            const int val = srcRow[x];
            if (!invert) {
                dstRow[x] = (val + 8 < localMean) ? 0 : 255;
            } else {
                dstRow[x] = (val > localMean + 8) ? 0 : 255;
            }
        }
    }
    return out;
}

std::vector<uint8_t> Upscale2xBilinear(const std::vector<uint8_t>& src, int w, int h) {
    const int dw = w * 2;
    const int dh = h * 2;
    std::vector<uint8_t> dst(static_cast<size_t>(dw) * dh);

    for (int dy = 0; dy < dh; ++dy) {
        const float sy = (static_cast<float>(dy) + 0.5f) * 0.5f - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, h - 1);
        const int y1 = std::min(h - 1, y0 + 1);
        const float fy = std::clamp(sy - static_cast<float>(y0), 0.0f, 1.0f);

        const uint8_t* row0 = src.data() + static_cast<size_t>(y0) * w;
        const uint8_t* row1 = src.data() + static_cast<size_t>(y1) * w;
        uint8_t* dstRow = dst.data() + static_cast<size_t>(dy) * dw;

        for (int dx = 0; dx < dw; ++dx) {
            const float sx = (static_cast<float>(dx) + 0.5f) * 0.5f - 0.5f;
            const int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, w - 1);
            const int x1 = std::min(w - 1, x0 + 1);
            const float fx = std::clamp(sx - static_cast<float>(x0), 0.0f, 1.0f);

            const float top = static_cast<float>(row0[x0]) * (1.0f - fx) + static_cast<float>(row0[x1]) * fx;
            const float bot = static_cast<float>(row1[x0]) * (1.0f - fx) + static_cast<float>(row1[x1]) * fx;
            const float v = top * (1.0f - fy) + bot * fy;
            dstRow[dx] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
        }
    }
    return dst;
}

} // namespace

bool QrDecoder::IsWebUrl(const std::wstring& text) {
    const std::wstring trimmed = TrimWhitespace(text);
    size_t hostStart = 0;
    if (EqualsIgnoreCasePrefix(trimmed, L"https://", 8)) {
        hostStart = 8;
    } else if (EqualsIgnoreCasePrefix(trimmed, L"http://", 7)) {
        hostStart = 7;
    } else {
        return false;
    }

    if (trimmed.size() <= hostStart) {
        return false;
    }

    // Reject any whitespace or control characters anywhere in the URL.
    for (wchar_t ch : trimmed) {
        if (ch <= 0x20 || ch == 0x7F) {
            return false;
        }
    }

    // Require a non-empty host before any '/', '?', or '#'.
    const size_t delim = trimmed.find_first_of(L"/?#", hostStart);
    const size_t hostEnd = (delim == std::wstring::npos) ? trimmed.size() : delim;
    return hostEnd > hostStart;
}

bool QrDecoder::DecodeBgra(
    const std::vector<uint8_t>& bgraPixels,
    int width,
    int height,
    std::vector<QrCodeItem>& outItems) {
    outItems.clear();

    if (width < 16 || height < 16) {
        return false;
    }
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (bgraPixels.size() < pixelCount * 4) {
        return false;
    }

    // Convert top-down BGRA to 8-bit grayscale luminance.
    std::vector<uint8_t> gray(pixelCount);
    const uint8_t* src = bgraPixels.data();
    for (size_t i = 0; i < pixelCount; ++i) {
        const uint32_t b = src[i * 4 + 0];
        const uint32_t g = src[i * 4 + 1];
        const uint32_t r = src[i * 4 + 2];
        gray[i] = static_cast<uint8_t>((77u * r + 150u * g + 29u * b) >> 8);
    }

    const int padPx = std::clamp(std::min(width, height) / 10, 12, 32);

    // Pass 1: Normal grayscale + white quiet zone.
    RunQuircPass(gray, width, height, padPx, 1.0, width, height, outItems);
    if (!outItems.empty()) return true;

    // Pass 2: Inverted grayscale (dark-mode white-on-black QR codes).
    const std::vector<uint8_t> inv = InvertGray(gray);
    RunQuircPass(inv, width, height, padPx, 1.0, width, height, outItems);
    if (!outItems.empty()) return true;

    // Pass 3: Local adaptive threshold via integral image (mixed dark/light windows, shadows, low contrast).
    const int radius = std::clamp(std::min(width, height) / 24, 9, 41);
    const std::vector<uint8_t> adapNorm = AdaptiveThreshold(gray, width, height, radius, false);
    RunQuircPass(adapNorm, width, height, padPx, 1.0, width, height, outItems);
    if (!outItems.empty()) return true;

    const std::vector<uint8_t> adapInv = AdaptiveThreshold(gray, width, height, radius, true);
    RunQuircPass(adapInv, width, height, padPx, 1.0, width, height, outItems);
    if (!outItems.empty()) return true;

    // Pass 4: 2x bilinear upscale for tiny or dense QR codes.
    if (width <= 1200 && height <= 1200) {
        const std::vector<uint8_t> upGray = Upscale2xBilinear(gray, width, height);
        RunQuircPass(upGray, width * 2, height * 2, padPx * 2, 0.5, width, height, outItems);
        if (!outItems.empty()) return true;

        const std::vector<uint8_t> upInv = InvertGray(upGray);
        RunQuircPass(upInv, width * 2, height * 2, padPx * 2, 0.5, width, height, outItems);
        if (!outItems.empty()) return true;
    }

    return !outItems.empty();
}

} // namespace justsnip

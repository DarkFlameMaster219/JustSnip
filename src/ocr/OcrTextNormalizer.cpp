#include "ocr/OcrTextNormalizer.h"

namespace justsnip {

bool OcrTextNormalizer::IsCjkOrFullWidth(wchar_t ch) {
    const uint32_t c = static_cast<uint32_t>(ch);
    return (c >= 0x4E00 && c <= 0x9FFF) || // CJK Unified Ideographs
           (c >= 0x3400 && c <= 0x4DBF) || // CJK Extension A
           (c >= 0x3000 && c <= 0x303F) || // CJK Symbols & Punctuation
           (c >= 0xFF00 && c <= 0xFFEF) || // Fullwidth Forms
           (c >= 0x3040 && c <= 0x30FF) || // Hiragana / Katakana
           (c >= 0xAC00 && c <= 0xD7AF);   // Hangul
}

std::wstring OcrTextNormalizer::NormalizeLine(const std::wstring& rawLine) {
    std::wstring out;
    out.reserve(rawLine.size());

    for (size_t i = 0; i < rawLine.size(); ++i) {
        const wchar_t ch = rawLine[i];
        if (ch == L' ') {
            // Drop single space if either adjacent non-space char is CJK/Fullwidth
            if (!out.empty() && i + 1 < rawLine.size()) {
                const wchar_t prev = out.back();
                const wchar_t next = rawLine[i + 1];
                if (IsCjkOrFullWidth(prev) && IsCjkOrFullWidth(next)) {
                    continue;
                }
                if ((IsCjkOrFullWidth(prev) && next == L'，') ||
                    (IsCjkOrFullWidth(prev) && next == L'。')) {
                    continue;
                }
            }
        }
        out.push_back(ch);
    }

    // Trim leading/trailing whitespace
    const size_t first = out.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) {
        return L"";
    }
    const size_t last = out.find_last_not_of(L" \t\r\n");
    return out.substr(first, last - first + 1);
}

std::wstring OcrTextNormalizer::JoinLines(const std::vector<std::wstring>& rawLines) {
    std::wstring result;
    for (const auto& raw : rawLines) {
        const std::wstring cleaned = NormalizeLine(raw);
        if (cleaned.empty()) continue;
        if (!result.empty()) {
            result += L"\r\n";
        }
        result += cleaned;
    }
    return result;
}

} // namespace justsnip

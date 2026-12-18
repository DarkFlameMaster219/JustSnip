#pragma once

#include <string>
#include <vector>

namespace justsnip {

// Cleans artificial spaces that Windows.Media.Ocr inserts between consecutive CJK characters,
// while preserving spaces between Latin/ASCII words and numbers.
class OcrTextNormalizer {
public:
    static bool IsCjkOrFullWidth(wchar_t ch);
    static std::wstring NormalizeLine(const std::wstring& rawLine);
    static std::wstring JoinLines(const std::vector<std::wstring>& rawLines);
};

} // namespace justsnip

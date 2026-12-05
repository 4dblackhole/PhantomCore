#include "Text/TextWrap.h"


namespace PhantomCore
{
namespace
{
    // Shares of the font size: wide glyphs (from the Hangul Jamo block on), a space and the rest.
    constexpr wchar_t FirstWide = 0x1100;
    constexpr float WideShare = 1.0F, SpaceShare = 0.3F, NarrowShare = 0.6F;
    // Kana through the CJK Unified Ideographs, and the CJK Compatibility Ideographs.
    constexpr wchar_t FirstKana = 0x3040, LastUnifiedHan = 0x9FFF;
    constexpr wchar_t FirstCompatibilityHan = 0xF900, LastCompatibilityHan = 0xFAFF;

    [[nodiscard]] bool BreaksAnywhere(const wchar_t character) noexcept
    {
        const bool kanaOrHan = character >= FirstKana && character <= LastUnifiedHan;
        return kanaOrHan || (character >= FirstCompatibilityHan && character <= LastCompatibilityHan);
    }

    void TrimBack(std::wstring& text)
    {
        while (!text.empty() && text.back() == L' ')
            text.pop_back();
    }

    void TrimFront(std::wstring& text)
    {
        const std::size_t first = text.find_first_not_of(L' ');
        text.erase(0, first == std::wstring::npos ? text.size() : first);
    }
}

float EstimateGlyphWidth(const wchar_t character, const float size) noexcept
{
    if (character >= FirstWide)
        return size * WideShare;
    return size * (character == L' ' ? SpaceShare : NarrowShare);
}

float EstimateTextWidth(const std::wstring_view text, const float size) noexcept
{
    float width = 0.0F;
    for (const wchar_t character : text)
        width += EstimateGlyphWidth(character, size);
    return width;
}

std::wstring WrapText(const std::wstring_view text, const float size, const float width)
{
    std::wstring result, line;
    float lineWidth = 0.0F;
    std::size_t breakAfter = std::wstring::npos;
    for (const wchar_t character : text)
    {
        if (character == L'\n')
        {
            result += line + L'\n';
            line.clear();
            lineWidth = 0.0F;
            breakAfter = std::wstring::npos;
            continue;
        }
        line += character;
        lineWidth += EstimateGlyphWidth(character, size);
        if (character == L' ' || BreaksAnywhere(character))
            breakAfter = line.size();
        if (lineWidth <= width || line.size() == 1)
            continue;
        // Break at the last opportunity before this glyph, or else just before it.
        const bool earlierBreak = breakAfter != std::wstring::npos && breakAfter < line.size();
        const std::size_t cut = earlierBreak ? breakAfter : line.size() - 1;
        std::wstring head = line.substr(0, cut);
        TrimBack(head);
        result += head + L'\n';
        line.erase(0, cut);
        TrimFront(line);
        lineWidth = EstimateTextWidth(line, size);
        breakAfter = std::wstring::npos;
    }
    return result + line;
}

} // namespace PhantomCore

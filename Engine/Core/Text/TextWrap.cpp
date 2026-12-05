#include "Text/TextWrap.h"


namespace PhantomCore
{
namespace
{
    constexpr char32_t FirstWide = 0x1100;
    // Kana through the CJK Unified Ideographs, and the CJK Compatibility Ideographs.
    constexpr char32_t FirstKana = 0x3040, LastUnifiedHan = 0x9FFF;
    constexpr char32_t FirstCompatibilityHan = 0xF900, LastCompatibilityHan = 0xFAFF;
    constexpr wchar_t FirstHighSurrogate = 0xD800, LastHighSurrogate = 0xDBFF;
    constexpr wchar_t FirstLowSurrogate = 0xDC00, LastLowSurrogate = 0xDFFF;
    constexpr char32_t SupplementaryBase = 0x10000;
    constexpr int SurrogateShift = 10;

    [[nodiscard]] bool IsHighSurrogate(const wchar_t unit) noexcept
    {
        return unit >= FirstHighSurrogate && unit <= LastHighSurrogate;
    }

    // The character at index and how many UTF-16 units it takes (a lone surrogate counts as itself).
    struct Character
    {
        char32_t code{};
        std::size_t units{1};
    };

    [[nodiscard]] Character At(const std::wstring_view text, const std::size_t index) noexcept
    {
        const wchar_t unit = text[index];
        const bool high = IsHighSurrogate(unit);
        if (!high || index + 1 >= text.size())
            return {unit, 1};
        const wchar_t next = text[index + 1];
        if (next < FirstLowSurrogate || next > LastLowSurrogate)
            return {unit, 1};
        const char32_t highBits = static_cast<char32_t>(unit) - FirstHighSurrogate;
        const char32_t lowBits = static_cast<char32_t>(next) - FirstLowSurrogate;
        const char32_t code = SupplementaryBase + (highBits << SurrogateShift) + lowBits;
        return {code, 2};
    }

    [[nodiscard]] bool BreaksAnywhere(const char32_t character) noexcept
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

float EstimateGlyphWidth(const char32_t character, const float size, const GlyphShares shares) noexcept
{
    if (character >= FirstWide)
        return size * shares.wide;
    return size * (character == U' ' ? shares.space : shares.narrow);
}

// One step per unit (lists measure every item when they open): a pair's high half stands for the whole code point,
// which is wide like the half itself, and its low half adds nothing. A lone surrogate counts as itself, as in At.
float EstimateTextWidth(const std::wstring_view text, const float size, const GlyphShares shares) noexcept
{
    float width = 0.0F;
    for (std::size_t index = 0; index < text.size(); ++index)
    {
        const wchar_t unit = text[index];
        const bool low = unit >= FirstLowSurrogate && unit <= LastLowSurrogate;
        if (low && index > 0 && IsHighSurrogate(text[index - 1]))
            continue;
        width += EstimateGlyphWidth(unit, size, shares);
    }
    return width;
}

std::wstring WrapText(const std::wstring_view text, const float size, const float width, const GlyphShares shares)
{
    std::wstring result, line;
    float lineWidth = 0.0F;
    std::size_t breakAfter = std::wstring::npos;
    for (std::size_t index = 0; index < text.size();)
    {
        const Character character = At(text, index);
        const std::wstring_view units = text.substr(index, character.units);
        index += character.units;
        if (character.code == U'\n')
        {
            result += line + L'\n';
            line.clear();
            lineWidth = 0.0F;
            breakAfter = std::wstring::npos;
            continue;
        }
        const std::size_t start = line.size();
        line += units;
        lineWidth += EstimateGlyphWidth(character.code, size, shares);
        if (character.code == U' ' || BreaksAnywhere(character.code))
            breakAfter = line.size();
        if (lineWidth <= width || start == 0)
            continue;
        // Break at the last opportunity before this character, or else just before it.
        const bool earlierBreak = breakAfter != std::wstring::npos && breakAfter <= start;
        const std::size_t cut = earlierBreak ? breakAfter : start;
        std::wstring head = line.substr(0, cut);
        TrimBack(head);
        result += head + L'\n';
        line.erase(0, cut);
        TrimFront(line);
        lineWidth = EstimateTextWidth(line, size, shares);
        breakAfter = std::wstring::npos;
    }
    return result + line;
}

std::wstring ShortenText(const std::wstring_view text, const float size, const float width, const GlyphShares shares)
{
    if (EstimateTextWidth(text, size, shares) <= width)
        return std::wstring(text);
    constexpr wchar_t Ellipsis = 0x2026;
    const float room = width - EstimateGlyphWidth(Ellipsis, size, shares);
    float used = 0.0F;
    std::size_t end = 0;
    while (end < text.size())
    {
        const Character character = At(text, end);
        const float next = used + EstimateGlyphWidth(character.code, size, shares);
        if (next > room)
            break;
        used = next;
        end += character.units;
    }
    std::wstring shortened(text.substr(0, end));
    TrimBack(shortened);
    shortened.push_back(Ellipsis);
    return shortened;
}

} // namespace PhantomCore

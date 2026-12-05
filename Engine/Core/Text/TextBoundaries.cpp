#include "Text/TextBoundaries.h"

#include <algorithm>
#include <array>


namespace PhantomCore
{
namespace
{
    constexpr wchar_t HighSurrogateFirst = 0xD800;
    constexpr wchar_t LowSurrogateFirst = 0xDC00;
    constexpr wchar_t SurrogateLast = 0xDFFF;
    constexpr char32_t SupplementaryBase = 0x10000;
    constexpr unsigned SurrogateShift = 10;

    struct CodePointRange
    {
        char32_t first{};
        char32_t last{};
    };

    // White space a single-line field can hold (control characters never get in).
    constexpr std::array SpaceRanges{
        CodePointRange{0x0020, 0x0020}, CodePointRange{0x00A0, 0x00A0}, CodePointRange{0x1680, 0x1680},
        CodePointRange{0x2000, 0x200A}, CodePointRange{0x202F, 0x202F}, CodePointRange{0x205F, 0x205F},
        CodePointRange{0x3000, 0x3000}};
    // Punctuation and symbols: ASCII, Latin-1, general punctuation, CJK symbols and punctuation, full-width forms.
    constexpr std::array PunctuationRanges{
        CodePointRange{0x0021, 0x002F}, CodePointRange{0x003A, 0x0040}, CodePointRange{0x005B, 0x0060},
        CodePointRange{0x007B, 0x007E}, CodePointRange{0x00A1, 0x00BF}, CodePointRange{0x00D7, 0x00D7},
        CodePointRange{0x00F7, 0x00F7}, CodePointRange{0x2010, 0x2027}, CodePointRange{0x2030, 0x205E},
        CodePointRange{0x3001, 0x3004}, CodePointRange{0x3008, 0x3020}, CodePointRange{0x30FB, 0x30FB},
        CodePointRange{0xFF01, 0xFF0F}, CodePointRange{0xFF1A, 0xFF20}, CodePointRange{0xFF3B, 0xFF40},
        CodePointRange{0xFF5B, 0xFF65}};

    template <std::size_t Count>
    [[nodiscard]] bool InRanges(const std::array<CodePointRange, Count>& ranges, const char32_t codePoint) noexcept
    {
        return std::ranges::any_of(ranges, [codePoint](const CodePointRange& range) {
            return codePoint >= range.first && codePoint <= range.last;
        });
    }

    [[nodiscard]] TextCharacterClass ClassAt(const std::wstring_view text, const std::size_t index) noexcept
    {
        return ClassifyCharacter(CodePointAt(text, index));
    }
}

bool IsHighSurrogate(const wchar_t unit) noexcept
{
    return unit >= HighSurrogateFirst && unit < LowSurrogateFirst;
}

bool IsLowSurrogate(const wchar_t unit) noexcept
{
    return unit >= LowSurrogateFirst && unit <= SurrogateLast;
}

char32_t CodePointAt(const std::wstring_view text, const std::size_t index) noexcept
{
    if (index >= text.size())
        return 0;
    const wchar_t unit = text[index];
    const bool paired = IsHighSurrogate(unit) && index + 1 < text.size() && IsLowSurrogate(text[index + 1]);
    if (!paired)
        return static_cast<char32_t>(unit);
    return SupplementaryBase + ((static_cast<char32_t>(unit - HighSurrogateFirst) << SurrogateShift) |
                                static_cast<char32_t>(text[index + 1] - LowSurrogateFirst));
}

std::size_t NextCodePointBoundary(const std::wstring_view text, const std::size_t index) noexcept
{
    if (index >= text.size())
        return text.size();
    const bool paired = IsHighSurrogate(text[index]) && index + 1 < text.size() && IsLowSurrogate(text[index + 1]);
    return index + (paired ? 2 : 1);
}

std::size_t PreviousCodePointBoundary(const std::wstring_view text, const std::size_t index) noexcept
{
    const std::size_t at = std::min(index, text.size());
    if (at == 0)
        return 0;
    const bool paired = at >= 2 && IsLowSurrogate(text[at - 1]) && IsHighSurrogate(text[at - 2]);
    return at - (paired ? 2 : 1);
}

std::size_t FitCodePoints(const std::wstring_view text, const std::size_t limit) noexcept
{
    if (limit >= text.size())
        return text.size();
    // A cut between a high and a low surrogate drops the high one too.
    const bool splitsPair = limit > 0 && IsHighSurrogate(text[limit - 1]) && IsLowSurrogate(text[limit]);
    return splitsPair ? limit - 1 : limit;
}

std::size_t NextCaretBoundary(const std::wstring_view text, const std::span<const CaretStop> stops,
                              const std::size_t index) noexcept
{
    if (!CaretStopsMatch(stops, text.size()))
        return NextCodePointBoundary(text, index);
    const auto after = std::ranges::upper_bound(stops, index, {}, &CaretStop::index);
    return after != stops.end() ? after->index : text.size();
}

std::size_t PreviousCaretBoundary(const std::wstring_view text, const std::span<const CaretStop> stops,
                                  const std::size_t index) noexcept
{
    if (!CaretStopsMatch(stops, text.size()))
        return PreviousCodePointBoundary(text, index);
    const auto atOrAfter = std::ranges::lower_bound(stops, index, {}, &CaretStop::index);
    return atOrAfter == stops.begin() ? 0 : (atOrAfter - 1)->index;
}

TextCharacterClass ClassifyCharacter(const char32_t codePoint) noexcept
{
    if (InRanges(SpaceRanges, codePoint))
        return TextCharacterClass::Space;
    if (InRanges(PunctuationRanges, codePoint))
        return TextCharacterClass::Punctuation;
    return TextCharacterClass::Word;
}

std::size_t NextWordStop(const std::wstring_view text, const std::size_t index) noexcept
{
    std::size_t at = std::min(index, text.size());
    while (at < text.size() && ClassAt(text, at) == TextCharacterClass::Space)
        at = NextCodePointBoundary(text, at);
    if (at == text.size())
        return at;
    const TextCharacterClass run = ClassAt(text, at);
    while (at < text.size() && ClassAt(text, at) == run)
        at = NextCodePointBoundary(text, at);
    return at;
}

std::size_t PreviousWordStop(const std::wstring_view text, const std::size_t index) noexcept
{
    std::size_t at = std::min(index, text.size());
    const auto classBefore = [text](const std::size_t position) {
        return ClassAt(text, PreviousCodePointBoundary(text, position));
    };
    while (at > 0 && classBefore(at) == TextCharacterClass::Space)
        at = PreviousCodePointBoundary(text, at);
    if (at == 0)
        return 0;
    const TextCharacterClass run = classBefore(at);
    while (at > 0 && classBefore(at) == run)
        at = PreviousCodePointBoundary(text, at);
    return at;
}

std::pair<std::size_t, std::size_t> WordAt(const std::wstring_view text, const std::size_t index) noexcept
{
    if (text.empty())
        return {0, 0};
    const std::size_t start = index >= text.size() ? PreviousCodePointBoundary(text, text.size())
                                                   : PreviousCodePointBoundary(text, NextCodePointBoundary(text, index));
    const TextCharacterClass run = ClassAt(text, start);
    std::size_t begin = start;
    while (begin > 0)
    {
        const std::size_t previous = PreviousCodePointBoundary(text, begin);
        if (ClassAt(text, previous) != run)
            break;
        begin = previous;
    }
    std::size_t end = start;
    while (end < text.size() && ClassAt(text, end) == run)
        end = NextCodePointBoundary(text, end);
    return {begin, end};
}

} // namespace PhantomCore

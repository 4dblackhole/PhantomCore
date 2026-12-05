#include "Text/SearchText.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr std::wstring_view WhiteSpace = L" \t\r\n\f\v\u3000";

    // Hangul syllables: initial by vowel by final, from U+AC00.
    constexpr wchar_t FirstSyllable = 0xAC00, LastSyllable = 0xD7A3;
    constexpr int VowelCount = 21, FinalCount = 28;
    // The syllable parts as Hangul compatibility letters, which the IME composes with: 19 initials, 21 vowels from
    // U+314F, and 27 finals (index 0 is none).
    constexpr std::array<wchar_t, 19> Initials{0x3131, 0x3132, 0x3134, 0x3137, 0x3138, 0x3139, 0x3141, 0x3142, 0x3143, 0x3145,
                                               0x3146, 0x3147, 0x3148, 0x3149, 0x314A, 0x314B, 0x314C, 0x314D, 0x314E};
    constexpr wchar_t FirstVowel = 0x314F;
    constexpr std::array<wchar_t, FinalCount> Finals{0,      0x3131, 0x3132, 0x3133, 0x3134, 0x3135, 0x3136,
                                                     0x3137, 0x3139, 0x313A, 0x313B, 0x313C, 0x313D, 0x313E,
                                                     0x313F, 0x3140, 0x3141, 0x3142, 0x3144, 0x3145, 0x3146,
                                                     0x3147, 0x3148, 0x314A, 0x314B, 0x314C, 0x314D, 0x314E};

    // Compound vowels and finals, typed as two keys, as their two letters. Double consonants (SSANGKIYEOK and the
    // like) are one key and stay whole.
    struct Split
    {
        wchar_t letter;
        wchar_t first;
        wchar_t second;
    };
    constexpr std::array<Split, 18> Splits{{{0x3133, 0x3131, 0x3145}, {0x3135, 0x3134, 0x3148}, {0x3136, 0x3134, 0x314E},
                                            {0x313A, 0x3139, 0x3131}, {0x313B, 0x3139, 0x3141}, {0x313C, 0x3139, 0x3142},
                                            {0x313D, 0x3139, 0x3145}, {0x313E, 0x3139, 0x314C}, {0x313F, 0x3139, 0x314D},
                                            {0x3140, 0x3139, 0x314E}, {0x3144, 0x3142, 0x3145}, {0x3158, 0x3157, 0x314F},
                                            {0x3159, 0x3157, 0x3150}, {0x315A, 0x3157, 0x3163}, {0x315D, 0x315C, 0x3153},
                                            {0x315E, 0x315C, 0x3154}, {0x315F, 0x315C, 0x3163}, {0x3162, 0x3161, 0x3163}}};

    void AppendLetter(std::wstring& folded, const wchar_t letter)
    {
        const auto split = std::ranges::find(Splits, letter, &Split::letter);
        if (split == Splits.end())
        {
            folded.push_back(letter);
            return;
        }
        folded.push_back(split->first);
        folded.push_back(split->second);
    }

    [[nodiscard]] std::wstring Lowercase(const std::wstring_view text)
    {
        std::wstring lower(text);
        if (lower.empty())
            return lower;
        // Lower case keeps the length nearly always: one call into a buffer as long as the text, a measured one if not.
        const int length = static_cast<int>(lower.size());
        std::wstring mapped(lower.size(), L'\0');
        int written = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, lower.data(), length, mapped.data(), length,
                                    nullptr, nullptr, 0);
        if (written <= 0)
        {
            const int needed = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, lower.data(), length, nullptr, 0,
                                             nullptr, nullptr, 0);
            mapped.assign(static_cast<std::size_t>(std::max(needed, 0)), L'\0');
            written = needed > 0 ? LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, lower.data(), length,
                                                 mapped.data(), needed, nullptr, nullptr, 0)
                                 : 0;
        }
        if (written > 0)
        {
            mapped.resize(static_cast<std::size_t>(written));
            return mapped;
        }
        // Without the system's tables, the C library's fold of each unit.
        for (wchar_t& unit : lower)
            unit = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(unit)));
        return lower;
    }
}

std::wstring SearchFold(const std::wstring_view text)
{
    const std::wstring lower = Lowercase(text);
    std::wstring folded;
    folded.reserve(lower.size());
    for (const wchar_t unit : lower)
    {
        const bool syllable = unit >= FirstSyllable && unit <= LastSyllable;
        if (!syllable)
        {
            AppendLetter(folded, unit);
            continue;
        }
        const int index = unit - FirstSyllable;
        folded.push_back(Initials[static_cast<std::size_t>(index / (VowelCount * FinalCount))]);
        AppendLetter(folded, static_cast<wchar_t>(FirstVowel + index / FinalCount % VowelCount));
        if (const wchar_t final = Finals[static_cast<std::size_t>(index % FinalCount)]; final != 0)
            AppendLetter(folded, final);
    }
    return folded;
}

std::vector<std::wstring> SearchWords(const std::wstring_view search)
{
    std::vector<std::wstring> words;
    std::size_t begin = search.find_first_not_of(WhiteSpace);
    while (begin != std::wstring_view::npos)
    {
        const std::size_t end = search.find_first_of(WhiteSpace, begin);
        words.push_back(SearchFold(search.substr(begin, end == std::wstring_view::npos ? end : end - begin)));
        begin = end == std::wstring_view::npos ? end : search.find_first_not_of(WhiteSpace, end);
    }
    return words;
}

bool ContainsSearchWords(const std::wstring_view folded, const std::span<const std::wstring> words) noexcept
{
    return std::ranges::all_of(words, [folded](const std::wstring& word) {
        return folded.find(word) != std::wstring_view::npos;
    });
}

} // namespace PhantomCore

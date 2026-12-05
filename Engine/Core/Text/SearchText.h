#pragma once

// How text searches compare text: one fold for the searched text and for what is typed, so a search finds an item
// however it is cased or how far its Hangul is composed. Lists use it; a game's own searches can too.

#include <span>
#include <string>
#include <string_view>
#include <vector>


namespace PhantomCore
{
// Lower case by Unicode's invariant rules (accented Latin, Cyrillic, fullwidth Latin) without touching the process
// locale, and Hangul as single compatibility letters: a syllable as its initial, vowel and final, and compound vowels
// and finals as their two letters (U+D55C HAN as HIEUH A NIEUN, U+AD6C GWA as KIYEOK O A). Text still being composed
// (H, HA, HAN, HAN+K, HAN+GU) then matches the finished word (HANGUK).
[[nodiscard]] std::wstring SearchFold(std::wstring_view text);

// The words of a search: its parts between white space (space, tab, line breaks, the ideographic space U+3000), each
// folded by SearchFold. A search of white space only has no words.
[[nodiscard]] std::vector<std::wstring> SearchWords(std::wstring_view search);

// Whether folded text (SearchFold) contains every word, anywhere.
[[nodiscard]] bool ContainsSearchWords(std::wstring_view folded, std::span<const std::wstring> words) noexcept;

} // namespace PhantomCore

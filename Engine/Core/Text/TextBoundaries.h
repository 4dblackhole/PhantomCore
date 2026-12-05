#pragma once

// Where a caret, a word or a cut may fall in UTF-16 text: never inside a surrogate pair, and on the renderer's
// cluster boundaries when its caret stops for the same text are known.

#include "Text/CaretGeometry.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>


namespace PhantomCore
{
// UTF-16 units of one text a renderer lays out and draws; the rest is not drawn. Text from files can be any
// length, and laying it out takes time and memory in proportion to it.
inline constexpr std::size_t MaximumDrawnTextUnits = 1000;

[[nodiscard]] bool IsHighSurrogate(wchar_t unit) noexcept;
[[nodiscard]] bool IsLowSurrogate(wchar_t unit) noexcept;
// The code point that starts at index (a lone surrogate stands for itself).
[[nodiscard]] char32_t CodePointAt(std::wstring_view text, std::size_t index) noexcept;
// The code point boundary after index (at most text.size()) and before it (at least 0).
[[nodiscard]] std::size_t NextCodePointBoundary(std::wstring_view text, std::size_t index) noexcept;
[[nodiscard]] std::size_t PreviousCodePointBoundary(std::wstring_view text, std::size_t index) noexcept;
// The longest start of text no more than limit units long that does not split a surrogate pair.
[[nodiscard]] std::size_t FitCodePoints(std::wstring_view text, std::size_t limit) noexcept;

// The caret boundary after and before index: a stop of stops when they match text, else a code point boundary.
[[nodiscard]] std::size_t NextCaretBoundary(std::wstring_view text, std::span<const CaretStop> stops,
                                            std::size_t index) noexcept;
[[nodiscard]] std::size_t PreviousCaretBoundary(std::wstring_view text, std::span<const CaretStop> stops,
                                                std::size_t index) noexcept;

// What a character counts as for word movement. Letters and digits of every script (Hangul, kana and Han
// included) are Word; white space is Space; ASCII, Latin-1, general, CJK and full-width punctuation and
// symbols are Punctuation.
enum class TextCharacterClass : std::uint8_t
{
    Word,
    Space,
    Punctuation,
};
[[nodiscard]] TextCharacterClass ClassifyCharacter(char32_t codePoint) noexcept;

// Ctrl+Right: past any white space, then to the end of the run of one class.
[[nodiscard]] std::size_t NextWordStop(std::wstring_view text, std::size_t index) noexcept;
// Ctrl+Left: back over any white space, then to the start of the run of one class.
[[nodiscard]] std::size_t PreviousWordStop(std::wstring_view text, std::size_t index) noexcept;
// [begin, end) of the run of one class holding the character at index (the one before it at the end of text).
[[nodiscard]] std::pair<std::size_t, std::size_t> WordAt(std::wstring_view text, std::size_t index) noexcept;

} // namespace PhantomCore

#pragma once

// Width estimates and line breaking for text the renderer lays out on one line. Widths are estimates per character
// (code point: a surrogate pair is one character) for layout before the renderer has measured a string.

#include <string>
#include <string_view>


namespace PhantomCore
{
// Shares of the font size one character takes: wide ones (from the Hangul Jamo block on: CJK, Hangul, emoji), a
// space and the rest.
struct GlyphShares
{
    float wide{1.0F};
    float space{0.3F};
    float narrow{0.6F};
};

// The estimated width of one character (a code point) at size.
[[nodiscard]] float EstimateGlyphWidth(char32_t character, float size, GlyphShares shares = {}) noexcept;
[[nodiscard]] float EstimateTextWidth(std::wstring_view text, float size, GlyphShares shares = {}) noexcept;
// text broken into lines ('\n') no wider than width by the estimates. Lines break after a space; Japanese kana and
// Han also break after any character, while Hangul words stay whole like Latin ones. A word wider than a line breaks
// inside it, between characters (never inside a surrogate pair). Breaks already in text stay.
[[nodiscard]] std::wstring WrapText(std::wstring_view text, float size, float width, GlyphShares shares = {});
// text when its estimate fits in width; else as many whole characters as fit with an ellipsis (U+2026) after them,
// or the ellipsis alone.
[[nodiscard]] std::wstring ShortenText(std::wstring_view text, float size, float width, GlyphShares shares = {});

} // namespace PhantomCore

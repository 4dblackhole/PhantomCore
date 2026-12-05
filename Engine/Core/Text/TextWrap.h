#pragma once

// Width estimates and line breaking for text the renderer lays out on one line. Widths are estimates per glyph
// (wide CJK and Hangul, space, the rest) for layout before the renderer has measured a string.

#include <string>
#include <string_view>


namespace PhantomCore
{
// The estimated width of one glyph at size.
[[nodiscard]] float EstimateGlyphWidth(wchar_t character, float size) noexcept;
[[nodiscard]] float EstimateTextWidth(std::wstring_view text, float size) noexcept;
// text broken into lines ('\n') no wider than width by the estimates. Lines break after a space; Japanese kana and
// Han also break after any character, while Hangul words stay whole like Latin ones. A word wider than a line breaks
// inside it. Breaks already in text stay.
[[nodiscard]] std::wstring WrapText(std::wstring_view text, float size, float width);

} // namespace PhantomCore

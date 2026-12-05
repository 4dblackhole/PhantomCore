#pragma once

// Caret positions of one line of text: where each caret stop lies, which stop a click is nearest to, and how far
// to scroll so the caret stays in view. Pure; the renderer publishes the stops it measured (TextMeasurement).

#include <cstddef>
#include <optional>
#include <span>


namespace PhantomCore
{
// A place the caret may stand: before the UTF-16 unit index, x units from the start of the laid-out line.
struct CaretStop
{
    std::size_t index{};
    float x{};

    [[nodiscard]] friend bool operator==(const CaretStop&, const CaretStop&) noexcept = default;
};

// The stops describe a text of textLength units: they start at 0, end at textLength and rise strictly.
[[nodiscard]] bool CaretStopsMatch(std::span<const CaretStop> stops, std::size_t textLength) noexcept;
// The x of the stop at index; empty when no stop stands there.
[[nodiscard]] std::optional<float> CaretX(std::span<const CaretStop> stops, std::size_t index) noexcept;
// The index of the stop nearest to x: a point between two stops goes to the closer one, a tie to the later.
// 0 for no stops.
[[nodiscard]] std::size_t NearestCaretIndex(std::span<const CaretStop> stops, float x) noexcept;
// The scroll (how far the line is moved left) that shows caretX inside a view viewWidth wide, changing scroll as
// little as possible and never leaving empty room after a line contentWidth wide.
[[nodiscard]] float ScrollToShowCaret(float scroll, float caretX, float viewWidth, float contentWidth) noexcept;

} // namespace PhantomCore

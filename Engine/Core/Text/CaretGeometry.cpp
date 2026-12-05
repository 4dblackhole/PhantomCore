#include "Text/CaretGeometry.h"

#include <algorithm>


namespace PhantomCore
{
bool CaretStopsMatch(const std::span<const CaretStop> stops, const std::size_t textLength) noexcept
{
    if (stops.empty() || stops.front().index != 0 || stops.back().index != textLength)
        return false;
    return std::ranges::adjacent_find(stops, [](const CaretStop& left, const CaretStop& right) {
               return left.index >= right.index;
           }) == stops.end();
}

std::optional<float> CaretX(const std::span<const CaretStop> stops, const std::size_t index) noexcept
{
    const auto found = std::ranges::lower_bound(stops, index, {}, &CaretStop::index);
    if (found == stops.end() || found->index != index)
        return std::nullopt;
    return found->x;
}

std::size_t NearestCaretIndex(const std::span<const CaretStop> stops, const float x) noexcept
{
    if (stops.empty())
        return 0;
    // The first stop at or after x; the one before it may be nearer.
    const auto after = std::ranges::lower_bound(stops, x, {}, &CaretStop::x);
    if (after == stops.begin())
        return after->index;
    if (after == stops.end())
        return stops.back().index;
    const auto before = after - 1;
    return x - before->x < after->x - x ? before->index : after->index;
}

float ScrollToShowCaret(const float scroll, const float caretX, const float viewWidth, const float contentWidth) noexcept
{
    float result = scroll;
    if (caretX - result > viewWidth)
        result = caretX - viewWidth;
    if (caretX < result)
        result = caretX;
    const float largest = std::max(0.0F, contentWidth - viewWidth);
    return std::clamp(result, 0.0F, largest);
}

} // namespace PhantomCore

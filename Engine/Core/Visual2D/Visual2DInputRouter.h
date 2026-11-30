#pragma once

#include "Visual2D/Visual2DCanvas.h"

#include <optional>


namespace PhantomCore
{
struct PointerInput
{
    Point position{};
    bool available{true};
    bool leftButtonDown{};
    bool leftButtonPressed{};
    bool leftButtonReleased{};
    float wheelDelta{};
    std::int64_t timestampTicks{};
};

// Converts pointer snapshots into hover, capture, release and click events.
class Visual2DInputRouter final
{
public:
    void Process(Visual2DCanvas& canvas, const PointerInput& input);
    void Reset(Visual2DCanvas& canvas) noexcept;
    // Call after moving or resizing interactive Canvas content beneath a
    // stationary pointer. The next Process refreshes hover and hit state.
    void InvalidateHitTest() noexcept;

    [[nodiscard]] NodeId HoveredNode() const noexcept;
    [[nodiscard]] NodeId CapturedNode() const noexcept;

private:
    struct PointerSnapshot
    {
        Point position{};
        bool available{};
    };

    [[nodiscard]] bool PointerChanged(const PointerInput& input) const noexcept;
    static void Dispatch(
        Visual2DCanvas& canvas,
        Visual2DNode& node,
        PointerEventType type,
        const PointerInput& input,
        PointerButton button = PointerButton::None);
    // The steps of Process. Each takes node ids and looks the node up itself.
    void ChangeHovered(
        Visual2DCanvas& canvas,
        NodeId next,
        const PointerInput& input);
    static void DispatchWheel(
        Visual2DCanvas& canvas,
        NodeId hitId,
        const PointerInput& input);
    void DispatchPress(
        Visual2DCanvas& canvas,
        NodeId hitId,
        const PointerInput& input);
    static void DispatchMove(
        Visual2DCanvas& canvas,
        NodeId targetId,
        const PointerInput& input);
    void DispatchRelease(
        Visual2DCanvas& canvas,
        NodeId hitId,
        NodeId capturedId,
        const PointerInput& input);

    NodeId hovered_{};
    NodeId captured_{};
    // The pointer of the last Process; empty before the first one and after Reset.
    std::optional<PointerSnapshot> previousPointer_;
    bool hitTestInvalidated_{true};
};

} // namespace PhantomCore

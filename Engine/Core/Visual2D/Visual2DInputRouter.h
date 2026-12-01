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

    // One Process call: the Canvas, the removal context Process holds open on its root for the handlers it
    // calls, and the pointer snapshot. It lives on the stack of Process.
    struct Pass
    {
        Visual2DCanvas& canvas;
        Visual2DNode::RemovalContext& removals;
        const PointerInput& input;
    };
    static void Dispatch(
        const Pass& pass,
        Visual2DNode& node,
        PointerEventType type,
        PointerButton button = PointerButton::None);
    // The steps of Process. Each takes node ids and looks the node up itself, since a handler of an earlier
    // step may have removed it.
    void ChangeHovered(const Pass& pass, NodeId next);
    static void DispatchWheel(const Pass& pass, NodeId hitId);
    void DispatchPress(const Pass& pass, NodeId hitId);
    static void DispatchMove(const Pass& pass, NodeId targetId);
    void DispatchRelease(const Pass& pass, NodeId hitId, NodeId capturedId);

    NodeId hovered_{};
    NodeId captured_{};
    // The pointer of the last Process; empty before the first one and after Reset.
    std::optional<PointerSnapshot> previousPointer_;
    bool hitTestInvalidated_{true};
};

} // namespace PhantomCore

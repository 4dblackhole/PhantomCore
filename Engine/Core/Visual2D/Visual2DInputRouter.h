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
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    // The node under the pointer and the node a press captured; empty when there is none.
    [[nodiscard]] std::optional<NodeId> HoveredNode() const noexcept;
    [[nodiscard]] std::optional<NodeId> CapturedNode() const noexcept;
    // Whether the last Process saw a left press, and the node that press hit (empty when it hit none). The
    // keyboard router moves the focus by them.
    [[nodiscard]] bool PressedInLastProcess() const noexcept;
    [[nodiscard]] std::optional<NodeId> LastPressedNode() const noexcept;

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
        PointerEvent::Kind kind);
    // The node with id in canvas; null for no id or a removed node.
    [[nodiscard]] static Visual2DNode* Find(Visual2DCanvas& canvas, std::optional<NodeId> id) noexcept;
    // The steps of Process. Each takes node ids (empty for none) and looks the node up itself, since a
    // handler of an earlier step may have removed it.
    void ChangeHovered(const Pass& pass, std::optional<NodeId> next);
    static void DispatchWheel(const Pass& pass, std::optional<NodeId> hitId);
    void DispatchPress(const Pass& pass, std::optional<NodeId> hitId);
    static void DispatchMove(const Pass& pass, std::optional<NodeId> targetId);
    void EndCapture(const Pass& pass, std::optional<NodeId> hitId);
    void DispatchRelease(const Pass& pass, std::optional<NodeId> hitId, std::optional<NodeId> capturedId);

    std::optional<NodeId> hovered_;
    std::optional<NodeId> captured_;
    // The pointer of the last Process; empty before the first one and after Reset.
    std::optional<PointerSnapshot> previousPointer_;
    bool hitTestInvalidated_{true};
    bool pressedInLastProcess_{};
    std::optional<NodeId> lastPressedNode_;
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

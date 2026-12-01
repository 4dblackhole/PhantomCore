#include "Visual2D/Visual2DInputRouter.h"

#include <array>


namespace PhantomCore
{
void Visual2DInputRouter::Process(
    Visual2DCanvas& canvas,
    const PointerInput& input)
{
    const bool pointerChanged = PointerChanged(input);
    const bool hasTransientInput =
        input.leftButtonPressed || input.leftButtonReleased ||
        input.wheelDelta != 0.0F;
    const bool refreshHitTest = hitTestInvalidated_ || pointerChanged;

    previousPointer_ = PointerSnapshot{input.position, input.available};

    // The unlimited Update loop commonly observes the same pointer state
    // thousands of times between OS input messages. Preserve hover and
    // capture without traversing the Canvas or emitting synthetic moves.
    if (!refreshHitTest && !hasTransientInput)
    {
        return;
    }
    // Handlers may remove nodes and components, their own included. Until Process returns they leave the
    // tree but stay alive, as in Canvas Update; each step finds its node again by id and skips a removed one.
    Visual2DNode::RemovalScope removals(canvas.root_, false);
    const Pass pass{canvas, removals.Context(), input};

    // Keep the cache dirty if a user hit-test callback throws.
    hitTestInvalidated_ = true;

    NodeId hitId = 0;
    if (input.available)
    {
        if (const Visual2DNode* hit = canvas.HitTest(input.position).node)
        {
            hitId = hit->Id();
        }
    }
    hitTestInvalidated_ = false;

    ChangeHovered(pass, hitId);
    DispatchWheel(pass, hitId);
    DispatchPress(pass, hitId);
    const NodeId capturedId = canvas.FindNode(captured_) != nullptr ? captured_ : 0;
    if (refreshHitTest)
    {
        DispatchMove(pass, capturedId != 0 ? capturedId : hitId);
    }
    DispatchRelease(pass, hitId, capturedId);
}

void Visual2DInputRouter::Reset(Visual2DCanvas& canvas) noexcept
{
    if (Visual2DNode* hovered = canvas.FindNode(hovered_))
    {
        hovered->SetHovered(false);
    }
    if (Visual2DNode* captured = canvas.FindNode(captured_))
    {
        captured->SetPressed(false);
    }
    hovered_ = 0;
    captured_ = 0;
    previousPointer_.reset();
    hitTestInvalidated_ = true;
}

void Visual2DInputRouter::InvalidateHitTest() noexcept
{
    hitTestInvalidated_ = true;
}

NodeId Visual2DInputRouter::HoveredNode() const noexcept
{
    return hovered_;
}

NodeId Visual2DInputRouter::CapturedNode() const noexcept
{
    return captured_;
}

// The pointer moved, appeared or disappeared since the last Process.
bool Visual2DInputRouter::PointerChanged(const PointerInput& input) const noexcept
{
    if (!previousPointer_.has_value() || input.available != previousPointer_->available)
    {
        return true;
    }
    if (!input.available)
    {
        return false;
    }
    return input.position.x != previousPointer_->position.x ||
        input.position.y != previousPointer_->position.y;
}

void Visual2DInputRouter::Dispatch(
    const Pass& pass,
    Visual2DNode& node,
    const PointerEventType type,
    const PointerButton button)
{
    // Indexed by PointerEventType.
    static constexpr std::array<Visual2DNode::PointerCallback, 7> callbacks{
        &Visual2DComponent::OnPointerEnter,
        &Visual2DComponent::OnPointerLeave,
        &Visual2DComponent::OnPointerMove,
        &Visual2DComponent::OnPointerWheel,
        &Visual2DComponent::OnPointerPress,
        &Visual2DComponent::OnPointerRelease,
        &Visual2DComponent::OnPointerClick};
    static_assert(static_cast<std::size_t>(PointerEventType::Enter) == 0);
    static_assert(static_cast<std::size_t>(PointerEventType::Click) + 1 == callbacks.size());
    const PointerInput& input = pass.input;
    const Point local = node.MapCanvasPointToLocal(input.position).value_or(Point{});
    node.DispatchPointerEvent(
        callbacks[static_cast<std::size_t>(type)],
        PointerEvent{
            type,
            button,
            input.position,
            local,
            input.timestampTicks,
            input.wheelDelta},
        pass.canvas.actions_,
        pass.removals);
}

void Visual2DInputRouter::ChangeHovered(const Pass& pass, const NodeId next)
{
    if (next != 0 && next == hovered_)
    {
        return;
    }
    if (Visual2DNode* previous = pass.canvas.FindNode(hovered_))
    {
        previous->SetHovered(false);
        Dispatch(pass, *previous, PointerEventType::Leave);
    }
    // The Leave handler may have removed the next node.
    Visual2DNode* const entered = pass.canvas.FindNode(next);
    hovered_ = entered != nullptr ? next : 0;
    if (entered != nullptr)
    {
        entered->SetHovered(true);
        Dispatch(pass, *entered, PointerEventType::Enter);
    }
}

void Visual2DInputRouter::DispatchWheel(const Pass& pass, const NodeId hitId)
{
    if (pass.input.wheelDelta == 0.0F)
    {
        return;
    }
    if (Visual2DNode* hit = pass.canvas.FindNode(hitId))
    {
        Dispatch(pass, *hit, PointerEventType::Wheel);
    }
}

void Visual2DInputRouter::DispatchPress(const Pass& pass, const NodeId hitId)
{
    if (!pass.input.leftButtonPressed)
    {
        return;
    }
    Visual2DNode* const hit = pass.canvas.FindNode(hitId);
    if (hit == nullptr)
    {
        return;
    }
    captured_ = hitId;
    hit->SetPressed(true);
    Dispatch(pass, *hit, PointerEventType::Press, PointerButton::Left);
}

void Visual2DInputRouter::DispatchMove(const Pass& pass, const NodeId targetId)
{
    if (Visual2DNode* target = pass.canvas.FindNode(targetId))
    {
        Dispatch(pass, *target, PointerEventType::Move);
    }
}

// Ends the capture: Release, then Click when the pointer is still over the
// captured node. A capture without a button still down also ends.
void Visual2DInputRouter::DispatchRelease(
    const Pass& pass,
    const NodeId hitId,
    const NodeId capturedId)
{
    const PointerInput& input = pass.input;
    if (input.leftButtonReleased && capturedId != 0)
    {
        if (Visual2DNode* captured = pass.canvas.FindNode(capturedId))
        {
            Dispatch(pass, *captured, PointerEventType::Release, PointerButton::Left);
        }
        // The Release handler may have removed the node.
        if (Visual2DNode* released = pass.canvas.FindNode(capturedId))
        {
            released->SetPressed(false);
            if (hitId == capturedId)
            {
                Dispatch(pass, *released, PointerEventType::Click, PointerButton::Left);
            }
        }
        captured_ = 0;
        return;
    }
    if (!input.leftButtonDown && !input.leftButtonPressed)
    {
        if (Visual2DNode* captured = pass.canvas.FindNode(capturedId))
        {
            captured->SetPressed(false);
        }
        captured_ = 0;
    }
}

} // namespace PhantomCore

#include "Visual2D/Visual2DInputRouter.h"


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

    // A handler may remove nodes, and outside Canvas Update a removed node is
    // destroyed at once. Every step below therefore finds its node again by id
    // and skips its work when the node is gone.
    ChangeHovered(canvas, hitId, input);
    DispatchWheel(canvas, hitId, input);
    DispatchPress(canvas, hitId, input);
    const NodeId capturedId = canvas.FindNode(captured_) != nullptr ? captured_ : 0;
    if (refreshHitTest)
    {
        DispatchMove(canvas, capturedId != 0 ? capturedId : hitId, input);
    }
    DispatchRelease(canvas, hitId, capturedId, input);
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
    Visual2DCanvas& canvas,
    Visual2DNode& node,
    const PointerEventType type,
    const PointerInput& input,
    const PointerButton button)
{
    const Point local = node.MapCanvasPointToLocal(input.position).value_or(Point{});
    node.DispatchPointerEvent(
        PointerEvent{
            type,
            button,
            input.position,
            local,
            input.timestampTicks,
            input.wheelDelta},
        canvas.actions_);
}

void Visual2DInputRouter::ChangeHovered(
    Visual2DCanvas& canvas,
    const NodeId next,
    const PointerInput& input)
{
    if (next != 0 && next == hovered_)
    {
        return;
    }
    if (Visual2DNode* previous = canvas.FindNode(hovered_))
    {
        previous->SetHovered(false);
        Dispatch(canvas, *previous, PointerEventType::Leave, input);
    }
    // The Leave handler may have removed the next node.
    Visual2DNode* const entered = canvas.FindNode(next);
    hovered_ = entered != nullptr ? next : 0;
    if (entered != nullptr)
    {
        entered->SetHovered(true);
        Dispatch(canvas, *entered, PointerEventType::Enter, input);
    }
}

void Visual2DInputRouter::DispatchWheel(
    Visual2DCanvas& canvas,
    const NodeId hitId,
    const PointerInput& input)
{
    if (input.wheelDelta == 0.0F)
    {
        return;
    }
    if (Visual2DNode* hit = canvas.FindNode(hitId))
    {
        Dispatch(canvas, *hit, PointerEventType::Wheel, input);
    }
}

void Visual2DInputRouter::DispatchPress(
    Visual2DCanvas& canvas,
    const NodeId hitId,
    const PointerInput& input)
{
    if (!input.leftButtonPressed)
    {
        return;
    }
    Visual2DNode* const hit = canvas.FindNode(hitId);
    if (hit == nullptr)
    {
        return;
    }
    captured_ = hitId;
    hit->SetPressed(true);
    Dispatch(
        canvas,
        *hit,
        PointerEventType::Press,
        input,
        PointerButton::Left);
}

void Visual2DInputRouter::DispatchMove(
    Visual2DCanvas& canvas,
    const NodeId targetId,
    const PointerInput& input)
{
    if (Visual2DNode* target = canvas.FindNode(targetId))
    {
        Dispatch(canvas, *target, PointerEventType::Move, input);
    }
}

// Ends the capture: Release, then Click when the pointer is still over the
// captured node. A capture without a button still down also ends.
void Visual2DInputRouter::DispatchRelease(
    Visual2DCanvas& canvas,
    const NodeId hitId,
    const NodeId capturedId,
    const PointerInput& input)
{
    if (input.leftButtonReleased && capturedId != 0)
    {
        if (Visual2DNode* captured = canvas.FindNode(capturedId))
        {
            Dispatch(
                canvas,
                *captured,
                PointerEventType::Release,
                input,
                PointerButton::Left);
        }
        // The Release handler may have removed the node.
        if (Visual2DNode* released = canvas.FindNode(capturedId))
        {
            released->SetPressed(false);
            if (hitId == capturedId)
            {
                Dispatch(
                    canvas,
                    *released,
                    PointerEventType::Click,
                    input,
                    PointerButton::Left);
            }
        }
        captured_ = 0;
        return;
    }
    if (!input.leftButtonDown && !input.leftButtonPressed)
    {
        if (Visual2DNode* captured = canvas.FindNode(capturedId))
        {
            captured->SetPressed(false);
        }
        captured_ = 0;
    }
}

} // namespace PhantomCore

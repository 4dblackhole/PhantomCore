#include "Visual2D/Visual2DInputRouter.h"

#include <algorithm>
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

    pressedInLastProcess_ = input.leftButtonPressed;
    lastPressedNode_.reset();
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

    std::optional<NodeId> hitId;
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
    const std::optional<NodeId> capturedId = Find(canvas, captured_) != nullptr ? captured_ : std::nullopt;
    if (refreshHitTest)
    {
        DispatchMove(pass, capturedId.has_value() ? capturedId : hitId);
    }
    DispatchRelease(pass, hitId, capturedId);
}

void Visual2DInputRouter::Reset(Visual2DCanvas& canvas) noexcept
{
    if (Visual2DNode* hovered = Find(canvas, hovered_))
    {
        hovered->SetHovered(false);
    }
    if (Visual2DNode* captured = Find(canvas, captured_))
    {
        captured->SetPressed(false);
    }
    hovered_.reset();
    captured_.reset();
    previousPointer_.reset();
    pressedInLastProcess_ = false;
    lastPressedNode_.reset();
    hitTestInvalidated_ = true;
}

void Visual2DInputRouter::InvalidateHitTest() noexcept
{
    hitTestInvalidated_ = true;
}

std::optional<NodeId> Visual2DInputRouter::HoveredNode() const noexcept
{
    return hovered_;
}

std::optional<NodeId> Visual2DInputRouter::CapturedNode() const noexcept
{
    return captured_;
}

bool Visual2DInputRouter::PressedInLastProcess() const noexcept
{
    return pressedInLastProcess_;
}

std::optional<NodeId> Visual2DInputRouter::LastPressedNode() const noexcept
{
    return lastPressedNode_;
}

Visual2DNode* Visual2DInputRouter::Find(Visual2DCanvas& canvas, const std::optional<NodeId> id) noexcept
{
    return id.has_value() ? canvas.FindNode(*id) : nullptr;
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
    const PointerEvent::Kind kind)
{
    // Indexed by the kind, which is in PointerEventType order.
    static constexpr std::array<Visual2DNode::PointerCallback, 7> callbacks{
        &Visual2DComponent::OnPointerEnter,
        &Visual2DComponent::OnPointerLeave,
        &Visual2DComponent::OnPointerMove,
        &Visual2DComponent::OnPointerWheel,
        &Visual2DComponent::OnPointerPress,
        &Visual2DComponent::OnPointerRelease,
        &Visual2DComponent::OnPointerClick};
    static_assert(std::variant_size_v<PointerEvent::Kind> == callbacks.size());
    const PointerInput& input = pass.input;
    const Point local = node.MapCanvasPointToLocal(input.position).value_or(Point{});
    node.DispatchPointerEvent(
        callbacks[kind.index()],
        PointerEvent{kind, input.position, local, input.timestampTicks},
        pass.canvas.actions_,
        pass.removals);
}

void Visual2DInputRouter::ChangeHovered(const Pass& pass, const std::optional<NodeId> next)
{
    if (next.has_value() && next == hovered_)
    {
        return;
    }
    if (Visual2DNode* previous = Find(pass.canvas, hovered_))
    {
        previous->SetHovered(false);
        Dispatch(pass, *previous, PointerEvent::Leave{});
    }
    // The Leave handler may have removed the next node.
    Visual2DNode* const entered = Find(pass.canvas, next);
    hovered_ = entered != nullptr ? next : std::nullopt;
    if (entered != nullptr)
    {
        entered->SetHovered(true);
        Dispatch(pass, *entered, PointerEvent::Enter{});
    }
}

void Visual2DInputRouter::DispatchWheel(const Pass& pass, const std::optional<NodeId> hitId)
{
    if (pass.input.wheelDelta == 0.0F)
    {
        return;
    }
    Visual2DNode* const hit = Find(pass.canvas, hitId);
    if (hit == nullptr)
    {
        return;
    }
    Dispatch(pass, *hit, PointerEvent::Wheel{pass.input.wheelDelta});
    // The turn also reaches the nearest scroll area around the hit node (a card inside a list scrolls the list);
    // the hit node's handler may have removed it, so the walk starts from a fresh lookup.
    for (Visual2DNode* node = Find(pass.canvas, hitId); node != nullptr; node = node->Parent())
    {
        const bool takes = std::ranges::any_of(node->components_, [](const auto& component) {
            return component->TakesBubbledWheel();
        });
        if (!takes)
        {
            continue;
        }
        if (node->Id() != *hitId)
        {
            Dispatch(pass, *node, PointerEvent::Wheel{pass.input.wheelDelta});
        }
        return;
    }
}

void Visual2DInputRouter::DispatchPress(const Pass& pass, const std::optional<NodeId> hitId)
{
    if (!pass.input.leftButtonPressed)
    {
        return;
    }
    Visual2DNode* const hit = Find(pass.canvas, hitId);
    if (hit == nullptr)
    {
        return;
    }
    captured_ = hitId;
    lastPressedNode_ = hitId;
    hit->SetPressed(true);
    Dispatch(pass, *hit, PointerEvent::Press{PointerButton::Left});
}

void Visual2DInputRouter::DispatchMove(const Pass& pass, const std::optional<NodeId> targetId)
{
    if (Visual2DNode* target = Find(pass.canvas, targetId))
    {
        Dispatch(pass, *target, PointerEvent::Move{});
    }
}

// Ends the capture: Release, then Click when the pointer is still over the
// captured node. A capture without a button still down also ends.
void Visual2DInputRouter::DispatchRelease(
    const Pass& pass,
    const std::optional<NodeId> hitId,
    const std::optional<NodeId> capturedId)
{
    const PointerInput& input = pass.input;
    if (input.leftButtonReleased && capturedId.has_value())
    {
        if (Visual2DNode* captured = Find(pass.canvas, capturedId))
        {
            Dispatch(pass, *captured, PointerEvent::Release{PointerButton::Left});
        }
        // The Release handler may have removed the node.
        if (Visual2DNode* released = Find(pass.canvas, capturedId))
        {
            released->SetPressed(false);
            if (hitId == capturedId)
            {
                Dispatch(pass, *released, PointerEvent::Click{PointerButton::Left});
            }
        }
        captured_.reset();
        return;
    }
    if (!input.leftButtonDown && !input.leftButtonPressed)
    {
        if (Visual2DNode* captured = Find(pass.canvas, capturedId))
        {
            captured->SetPressed(false);
        }
        captured_.reset();
    }
}

} // namespace PhantomCore

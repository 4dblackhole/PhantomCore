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
    elapsedSeconds_ = std::max(0.0, input.elapsedSeconds);
    clockSeconds_ += elapsedSeconds_;

    // The unlimited Update loop commonly observes the same pointer state
    // thousands of times between OS input messages. Preserve hover and
    // capture without traversing the Canvas or emitting synthetic moves.
    const bool hitTests = refreshHitTest || hasTransientInput;
    if (!hitTests && !DwellDue())
    {
        return;
    }
    // Handlers may remove nodes and components, their own included. Until Process returns they leave the
    // tree but stay alive, as in Canvas Update; each step finds its node again by id and skips a removed one.
    Visual2DNode::RemovalScope removals(canvas.root_, false);
    const Pass pass{canvas, removals.Context(), input};
    if (!hitTests)
    {
        DispatchDwells(pass);
        return;
    }

    // Keep the cache dirty if a user hit-test callback throws.
    hitTestInvalidated_ = true;

    std::optional<NodeId> hitId;
    if (input.available)
    {
        if (const Visual2DNode* hit = canvas.HitTest(input.position).node.Get())
        {
            hitId = hit->Id();
        }
    }
    hitTestInvalidated_ = false;
    ++hitTestRevision_;

    ChangeHovered(pass, hitId);
    DispatchWheel(pass, hitId);
    // The edge flags of one Process carry no order. A press held since an earlier Process can only have ended before
    // the new one began, so its capture ends first: its last Move, Release and Click.
    const bool endsEarlierPress =
        input.leftButtonPressed && input.leftButtonReleased && Find(canvas, captured_) != nullptr;
    if (endsEarlierPress)
    {
        if (refreshHitTest)
        {
            DispatchMove(pass, captured_);
        }
        EndCapture(pass, hitId);
    }
    DispatchPress(pass, hitId);
    const std::optional<NodeId> capturedId = Find(canvas, captured_) != nullptr ? captured_ : std::nullopt;
    if (refreshHitTest)
    {
        DispatchMove(pass, capturedId.has_value() ? capturedId : hitId);
    }
    DispatchRelease(pass, hitId, capturedId);
    // Last, so that a time a handler of this Process gave or took away counts.
    FollowStays(canvas);
    DispatchDwells(pass);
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
    stays_.clear();
    nextDwell_.reset();
    hitTestInvalidated_ = true;
    ++hitTestRevision_;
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

std::optional<Point> Visual2DInputRouter::PointerPosition() const noexcept
{
    const bool available = previousPointer_.has_value() && previousPointer_->available;
    return available ? std::optional<Point>{previousPointer_->position} : std::nullopt;
}

std::uint64_t Visual2DInputRouter::HitTestRevision() const noexcept
{
    return hitTestRevision_;
}

double Visual2DInputRouter::ClockSeconds() const noexcept
{
    return clockSeconds_;
}

double Visual2DInputRouter::ElapsedInLastProcess() const noexcept
{
    return elapsedSeconds_;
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
    static constexpr std::array<Visual2DNode::PointerCallback, 8> callbacks{
        &Visual2DComponent::OnPointerEnter,
        &Visual2DComponent::OnPointerLeave,
        &Visual2DComponent::OnPointerMove,
        &Visual2DComponent::OnPointerWheel,
        &Visual2DComponent::OnPointerPress,
        &Visual2DComponent::OnPointerRelease,
        &Visual2DComponent::OnPointerClick,
        &Visual2DComponent::DispatchDwell};
    static_assert(std::variant_size_v<PointerEvent::Kind> == callbacks.size());
    const PointerInput& input = pass.input;
    const Point local = node.MapCanvasPointToLocal(input.position).value_or(Point{});
    node.DispatchPointerEvent(
        callbacks[kind.index()],
        PointerEvent{kind, input.position, local, input.timestampTicks, &pass.canvas.Overlays()},
        pass.canvas.actions_,
        pass.removals);
}

void Visual2DInputRouter::ChangeHovered(const Pass& pass, const std::optional<NodeId> next)
{
    // A node hidden or disabled since it was entered lost its hover (EndPresses): it is left and entered again.
    const Visual2DNode* const same = next == hovered_ ? Find(pass.canvas, next) : nullptr;
    if (same != nullptr && same->IsHovered())
    {
        return;
    }
    if (Visual2DNode* previous = Find(pass.canvas, hovered_))
    {
        // Hidden or disabled, itself or with an ancestor: which nodes went is not known, so every stay ends.
        if (!previous->IsHovered())
        {
            stays_.clear();
        }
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
    // The turn goes up from the hit node until a node uses it (a card inside a list scrolls the list). A node that
    // passes the wheel (a menu's scrim) sends it to what lies below it. A handler may remove its node, so each step
    // finds the next node again by id.
    std::optional<NodeId> current = hitId;
    const Visual2DNode* const hit = Find(pass.canvas, hitId);
    const bool passes = hit != nullptr && std::ranges::any_of(hit->components_, [](const auto& component) {
        return component->PassesWheel();
    });
    if (passes)
    {
        const Visual2DNode* const below = pass.canvas.HitTest(pass.input.position, hit).node.Get();
        current = below != nullptr ? std::optional<NodeId>{below->Id()} : std::nullopt;
    }
    while (Visual2DNode* const node = Find(pass.canvas, current))
    {
        const Visual2DNode* const parent = node->Parent();
        const std::optional<NodeId> parentId = parent != nullptr ? std::optional<NodeId>{parent->Id()} : std::nullopt;
        Dispatch(pass, *node, PointerEvent::Wheel{pass.input.wheelDelta});
        const Visual2DNode* const after = Find(pass.canvas, current);
        const bool used = after != nullptr && std::ranges::any_of(after->components_, [](const auto& component) {
            return component->UsesWheel();
        });
        if (used)
        {
            return;
        }
        current = parentId;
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

// Ends the capture: Release, then Click when the pointer is still over the captured node.
void Visual2DInputRouter::EndCapture(const Pass& pass, const std::optional<NodeId> hitId)
{
    const std::optional<NodeId> capturedId = captured_;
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
}

// Ends the capture on a release. A press of this Process that is still held keeps it: the release belonged to an
// earlier press. A capture without a button still down also ends.
void Visual2DInputRouter::DispatchRelease(
    const Pass& pass,
    const std::optional<NodeId> hitId,
    const std::optional<NodeId> capturedId)
{
    const PointerInput& input = pass.input;
    const bool heldPress = input.leftButtonPressed && input.leftButtonDown;
    if (input.leftButtonReleased && capturedId.has_value() && !heldPress)
    {
        EndCapture(pass, hitId);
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

void Visual2DInputRouter::FollowStays(Visual2DCanvas& canvas)
{
    followed_.clear();
    nextDwell_.reset();
    for (const Visual2DNode* node = Find(canvas, hovered_); node != nullptr; node = node->Parent())
    {
        const NodeId id = node->Id();
        const auto known = std::ranges::find(stays_, id, &Stay::node);
        const Stay stay = known != stays_.end() ? *known : Stay{id, clockSeconds_ - elapsedSeconds_};
        bool dwells = false;
        for (const auto& component : node->components_)
        {
            const std::optional<double> time = component->DwellTime();
            if (!time.has_value())
                continue;
            dwells = true;
            const double due = stay.since + *time;
            if (!stay.reportedSeconds.has_value() || *time > *stay.reportedSeconds)
                nextDwell_ = std::min(nextDwell_.value_or(due), due);
        }
        if (dwells)
            followed_.push_back(stay);
    }
    stays_.swap(followed_);
}

void Visual2DInputRouter::DispatchDwells(const Pass& pass)
{
    if (!DwellDue())
    {
        return;
    }
    // A handler may remove or hide nodes, and may Reset this router: each step looks at the list and the nodes anew.
    for (std::size_t index = 0; index < stays_.size(); ++index)
    {
        const Visual2DNode* const hovered = Find(pass.canvas, hovered_);
        if (hovered == nullptr || !hovered->IsHovered())
        {
            // What the pointer is on is known again after the next hit test.
            nextDwell_.reset();
            return;
        }
        Stay& stay = stays_[index];
        const PointerEvent::Dwell event{clockSeconds_ - stay.since, stay.reportedSeconds};
        stay.reportedSeconds = event.staySeconds;
        if (Visual2DNode* const node = Find(pass.canvas, stay.node))
            Dispatch(pass, *node, event);
    }
    FollowStays(pass.canvas);
}

bool Visual2DInputRouter::DwellDue() const noexcept
{
    return nextDwell_.has_value() && clockSeconds_ >= *nextDwell_;
}

} // namespace PhantomCore

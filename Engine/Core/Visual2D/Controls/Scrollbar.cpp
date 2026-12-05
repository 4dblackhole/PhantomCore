#include "Visual2D/Controls/Scrollbar.h"

#include "Visual2D/Controls/ScrollView.h"
#include "Visual2D/Visual2DComponents.h"

#include <algorithm>
#include <utility>


namespace PhantomCore
{
namespace
{
    [[nodiscard]] Visual2DNode* FindChild(Visual2DNode& parent, const std::optional<NodeId> id) noexcept
    {
        if (!id.has_value())
            return nullptr;
        for (const auto& child : parent.Children())
        {
            if (child->Id() == *id)
                return child.get();
        }
        return nullptr;
    }

    [[nodiscard]] Visual2DNode& CreatePart(Visual2DNode& parent, std::string name)
    {
        Visual2DNode& node = parent.CreateChild(std::move(name));
        node.AddComponent<SpriteVisualComponent>();
        return node;
    }
}

ScrollbarComponent::ScrollbarComponent(ScrollbarStyle style) noexcept : style_(std::move(style))
{
}

const ScrollbarStyle& ScrollbarComponent::Style() const noexcept
{
    return style_;
}

void ScrollbarComponent::SetStyle(ScrollbarStyle style)
{
    style_ = std::move(style);
    painted_.reset();
    laidOutSize_ = {};
    Layout();
}

bool ScrollbarComponent::IsDragging() const noexcept
{
    return dragging_;
}

bool ScrollbarComponent::IsShown() const noexcept
{
    return shown_;
}

bool ScrollbarComponent::HitTest(const Point localPosition) const noexcept
{
    const Size size = Owner().NodeSize();
    const bool insideX = localPosition.x >= 0.0F && localPosition.x <= size.width;
    const bool insideY = localPosition.y >= 0.0F && localPosition.y <= size.height;
    return shown_ && insideX && insideY;
}

const ScrollViewComponent* ScrollbarComponent::View() const noexcept
{
    const Visual2DNode* parent = Owner().Parent();
    return parent != nullptr ? parent->GetComponent<ScrollViewComponent>() : nullptr;
}

ScrollViewComponent* ScrollbarComponent::View() noexcept
{
    Visual2DNode* parent = Owner().Parent();
    return parent != nullptr ? parent->GetComponent<ScrollViewComponent>() : nullptr;
}

ScrollbarComponent::Parts ScrollbarComponent::EnsureParts()
{
    Visual2DNode* rail = FindChild(Owner(), rail_);
    Visual2DNode* thumb = FindChild(Owner(), thumb_);
    if (rail == nullptr)
    {
        rail = &CreatePart(Owner(), "Scrollbar.Rail");
        rail_ = rail->Id();
        painted_.reset();
    }
    if (thumb == nullptr)
    {
        thumb = &CreatePart(Owner(), "Scrollbar.Thumb");
        thumb->SetZIndex(1);
        thumb_ = thumb->Id();
        painted_.reset();
    }
    return {*rail, *thumb};
}

bool ScrollbarComponent::Vertical() const noexcept
{
    const ScrollViewComponent* view = View();
    return view == nullptr || view->Axis() == ScrollAxis::Vertical;
}

float ScrollbarComponent::Length() const noexcept
{
    const Size size = Owner().NodeSize();
    return Vertical() ? size.height : size.width;
}

float ScrollbarComponent::ThumbLength() const noexcept
{
    const ScrollViewComponent* view = View();
    const float length = Length();
    if (view == nullptr || view->ContentLength() <= 0.0F)
        return length;
    const float minimum = std::min(style_.minimumThumbLength, length);
    return std::clamp(length * view->ViewportLength() / view->ContentLength(), minimum, length);
}

float ScrollbarComponent::Travel() const noexcept
{
    return std::max(Length() - ThumbLength(), 0.0F);
}

float ScrollbarComponent::ThumbStart() const noexcept
{
    const ScrollViewComponent* view = View();
    if (view == nullptr)
        return 0.0F;
    const float maximum = view->MaximumOffset();
    return maximum > 0.0F ? Travel() * view->Offset() / maximum : 0.0F;
}

void ScrollbarComponent::Layout()
{
    const ScrollViewComponent* view = View();
    shown_ = view != nullptr && view->IsScrollable() && Length() > 0.0F;
    const Parts parts = EnsureParts();
    parts.rail.SetVisible(shown_);
    parts.thumb.SetVisible(shown_);
    laidOutSize_ = Owner().NodeSize();
    if (view != nullptr)
        followedRevision_ = view->Revision();
    if (!shown_)
    {
        dragging_ = false;
        return;
    }
    const Size size = laidOutSize_;
    const float length = Length();
    const float thickness = Vertical() ? size.width : size.height;
    const float bar = thickness * style_.barRatio;
    const float inset = (thickness - bar) * 0.5F;
    const float thumb = ThumbLength();
    const float start = ThumbStart();
    if (Vertical())
    {
        // Y-up: position zero puts the thumb at the top of the strip.
        parts.rail.SetBounds({inset, 0.0F, bar, length});
        parts.thumb.SetBounds({inset, length - start - thumb, bar, thumb});
    }
    else
    {
        parts.rail.SetBounds({0.0F, inset, length, bar});
        parts.thumb.SetBounds({start, inset, thumb, bar});
    }
    Paint();
}

void ScrollbarComponent::Paint()
{
    const ControlState state = dragging_ ? ControlState::Pressed : pointed_ ? ControlState::Hovered : ControlState::Normal;
    if (painted_ == state)
        return;
    const Parts parts = EnsureParts();
    if (auto* rail = parts.rail.GetComponent<SpriteVisualComponent>())
        rail->SetStyle(StateColors::Solid(style_.rail));
    if (auto* thumb = parts.thumb.GetComponent<SpriteVisualComponent>())
        thumb->SetStyle(style_.thumb.Fixed(state));
    painted_ = state;
}

// Scrollability changes only with the content or viewport length (a new revision) or the size, so a bar laid out for
// both does nothing until one of them changes, hidden or shown.
void ScrollbarComponent::Update(double)
{
    const ScrollViewComponent* view = View();
    const Size size = Owner().NodeSize();
    const bool resized = size.width != laidOutSize_.width || size.height != laidOutSize_.height;
    const bool moved = view != nullptr && view->Revision() != followedRevision_;
    if (!resized && !moved)
    {
        // A press that ended elsewhere (OnPressEnded) shows here; Paint does nothing while the look is right.
        Paint();
        return;
    }
    // The content grew or shrank under a held thumb: the position follows the pointer again in the new range.
    if (dragging_ && pointer_.has_value())
    {
        DragTo(*pointer_);
        return;
    }
    Layout();
    if (pointer_.has_value())
    {
        pointed_ = shown_ && OnThumb(*pointer_);
        Paint();
    }
}

float ScrollbarComponent::AlongStrip(const Point canvasPosition) const
{
    // Measured in the strip's own units, so a scaled parent maps the pointer the same way.
    const Rect strip = Owner().BoundsInCanvas();
    const Size size = Owner().NodeSize();
    if (Vertical())
        return strip.height > 0.0F ? (strip.y + strip.height - canvasPosition.y) * size.height / strip.height : 0.0F;
    return strip.width > 0.0F ? (canvasPosition.x - strip.x) * size.width / strip.width : 0.0F;
}

bool ScrollbarComponent::OnThumb(const Point canvasPosition) const
{
    if (!Owner().BoundsInCanvas().Contains(canvasPosition))
        return false;
    const float along = AlongStrip(canvasPosition);
    const float start = ThumbStart();
    return along >= start && along <= start + ThumbLength();
}

void ScrollbarComponent::DragTo(const Point canvasPosition)
{
    ScrollViewComponent* view = View();
    if (view == nullptr)
        return;
    const float travel = Travel();
    const float start = std::clamp(AlongStrip(canvasPosition) - grab_, 0.0F, travel);
    static_cast<void>(view->SetOffset(travel > 0.0F ? view->MaximumOffset() * start / travel : 0.0F));
    Layout();
}

void ScrollbarComponent::OnPointerEnter(const PointerEvent& event, std::vector<Action>&)
{
    pointer_ = event.canvasPosition;
    pointed_ = OnThumb(event.canvasPosition);
    Paint();
}

void ScrollbarComponent::OnPointerLeave(const PointerEvent&, std::vector<Action>&)
{
    if (!dragging_)
        pointer_.reset();
    pointed_ = false;
    Paint();
}

void ScrollbarComponent::OnPointerMove(const PointerEvent& event, std::vector<Action>&)
{
    pointer_ = event.canvasPosition;
    pointed_ = OnThumb(event.canvasPosition);
    if (dragging_)
        DragTo(event.canvasPosition);
    Paint();
}

void ScrollbarComponent::OnPointerPress(const PointerEvent& event, std::vector<Action>&)
{
    if (event.Button() != PointerButton::Left || !IsShown())
        return;
    // The thumb keeps its grab point; a press on the rail centres the thumb under the pointer.
    grab_ = OnThumb(event.canvasPosition) ? AlongStrip(event.canvasPosition) - ThumbStart() : ThumbLength() * 0.5F;
    pointer_ = event.canvasPosition;
    dragging_ = true;
    DragTo(event.canvasPosition);
    Paint();
}

void ScrollbarComponent::OnPointerRelease(const PointerEvent& event, std::vector<Action>&)
{
    if (event.Button() != PointerButton::Left)
        return;
    dragging_ = false;
    pointed_ = OnThumb(event.canvasPosition);
    Paint();
}

// Only the state changes here; the next Update paints it.
void ScrollbarComponent::OnPressEnded() noexcept
{
    if (!dragging_)
        return;
    dragging_ = false;
    if (!Owner().IsHovered())
        pointer_.reset();
}

Visual2DNode& CreateScrollbar(Visual2DNode& scrollView, const Rect rail, ScrollbarStyle style, std::string name)
{
    Visual2DNode& node = scrollView.CreateChild(std::move(name));
    node.SetBounds(rail);
    node.SetZIndex(1);
    // The first Update lays it out from the view (hidden until the view can scroll).
    node.AddComponent<ScrollbarComponent>(std::move(style)).Update(0.0);
    return node;
}

} // namespace PhantomCore

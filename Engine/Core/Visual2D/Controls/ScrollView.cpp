#include "Visual2D/Controls/ScrollView.h"

#include "Visual2D/Visual2DComponents.h"
#include "Contract/ContractFailure.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char ContentName[] = "ScrollView.Content";

    [[nodiscard]] float Along(const ScrollAxis axis, const Size size) noexcept
    {
        return axis == ScrollAxis::Vertical ? size.height : size.width;
    }

    // A negative or NaN length is a caller's bug, as in the other Visual2D setters.
    void RequireFiniteNonNegative(const float value, const std::string_view what) noexcept
    {
        if (!std::isfinite(value) || value < 0.0F)
            FailContract(what);
    }
}

ScrollViewComponent::ScrollViewComponent(const ScrollAxis axis) noexcept : axis_(axis)
{
}

ScrollAxis ScrollViewComponent::Axis() const noexcept
{
    return axis_;
}

Visual2DNode* ScrollViewComponent::FindContent() noexcept
{
    if (!content_.has_value())
        return nullptr;
    for (const auto& child : Owner().Children())
    {
        if (child->Id() == *content_)
            return child.get();
    }
    return nullptr;
}

Visual2DNode& ScrollViewComponent::Content()
{
    if (Visual2DNode* content = FindContent())
        return *content;
    Visual2DNode& content = Owner().CreateChild(ContentName);
    content_ = content.Id();
    appliedSize_ = {};
    Apply();
    return content;
}

float ScrollViewComponent::ContentLength() const noexcept
{
    return contentLength_;
}

void ScrollViewComponent::SetContentLength(const float length)
{
    RequireFiniteNonNegative(length, "A scroll view's content length must be finite and non-negative.");
    if (contentLength_ == length)
        return;
    contentLength_ = length;
    ++revision_;
    Apply();
}

float ScrollViewComponent::ViewportLength() const noexcept
{
    return viewportLength_.value_or(Along(axis_, Owner().NodeSize()));
}

void ScrollViewComponent::SetViewportLength(const std::optional<float> length)
{
    if (length.has_value())
        RequireFiniteNonNegative(*length, "A scroll view's viewport length must be finite and non-negative.");
    if (viewportLength_ == length)
        return;
    viewportLength_ = length;
    ++revision_;
    Apply();
}

float ScrollViewComponent::Offset() const noexcept
{
    return offset_;
}

float ScrollViewComponent::MaximumOffset() const noexcept
{
    return std::max(contentLength_ - ViewportLength(), 0.0F);
}

bool ScrollViewComponent::IsScrollable() const noexcept
{
    return MaximumOffset() > 0.0F;
}

bool ScrollViewComponent::SetOffset(const float offset)
{
    if (!std::isfinite(offset))
        return false;
    const float clamped = std::clamp(offset, 0.0F, MaximumOffset());
    if (clamped == offset_)
        return false;
    offset_ = clamped;
    ++revision_;
    Apply();
    return true;
}

bool ScrollViewComponent::ScrollBy(const float delta)
{
    return SetOffset(offset_ + delta);
}

bool ScrollViewComponent::ScrollToShow(const float begin, const float end)
{
    const float viewport = ViewportLength();
    if (begin < offset_)
        return SetOffset(begin);
    if (end > offset_ + viewport)
        return SetOffset(end - viewport);
    return false;
}

float ScrollViewComponent::WheelStep() const noexcept
{
    return wheelStep_;
}

void ScrollViewComponent::SetWheelStep(const float step)
{
    RequireFiniteNonNegative(step, "A scroll view's wheel step must be finite and non-negative.");
    wheelStep_ = step;
}

std::uint64_t ScrollViewComponent::Revision() const noexcept
{
    return revision_;
}

// A resized view keeps its content the same size and its position in range.
void ScrollViewComponent::Update(double)
{
    const Size size = Owner().NodeSize();
    if (size.width == appliedSize_.width && size.height == appliedSize_.height)
        return;
    ++revision_;
    Apply();
}

void ScrollViewComponent::OnPointerWheel(const PointerEvent& event, std::vector<Action>&)
{
    if (const auto delta = event.WheelDelta())
        static_cast<void>(ScrollBy(-*delta * wheelStep_));
}

bool ScrollViewComponent::DragScrolls() const noexcept
{
    return dragScrolls_;
}

void ScrollViewComponent::SetDragScrolls(const bool dragScrolls) noexcept
{
    dragScrolls_ = dragScrolls;
    if (!dragScrolls_)
        dragPoint_.reset();
}

bool ScrollViewComponent::IsDragging() const noexcept
{
    return dragPoint_.has_value();
}

void ScrollViewComponent::OnPointerPress(const PointerEvent& event, std::vector<Action>&)
{
    if (dragScrolls_ && event.Button() == PointerButton::Left)
        dragPoint_ = event.localPosition;
}

// Y-up: a pointer moving up carries the content up (forward); moving right carries it right (back).
void ScrollViewComponent::OnPointerMove(const PointerEvent& event, std::vector<Action>&)
{
    if (!dragPoint_.has_value())
        return;
    const Point at = event.localPosition;
    const float delta = axis_ == ScrollAxis::Vertical ? at.y - dragPoint_->y : dragPoint_->x - at.x;
    dragPoint_ = at;
    static_cast<void>(ScrollBy(delta));
}

// The router ends the press on release, on Reset or when the view is hidden or disabled.
void ScrollViewComponent::OnPressEnded() noexcept
{
    dragPoint_.reset();
}

bool ScrollViewComponent::UsesWheel() const noexcept
{
    return IsScrollable();
}

void ScrollViewComponent::Apply()
{
    offset_ = std::clamp(offset_, 0.0F, MaximumOffset());
    const Size size = Owner().NodeSize();
    appliedSize_ = size;
    Visual2DNode* content = FindContent();
    if (content == nullptr)
        return;
    // Y-up: moving the content up shows what lies below its top. The clip is the content's (the viewport in its
    // own coordinates), so other children of the view, such as a scrollbar beside it, are not cut.
    const bool vertical = axis_ == ScrollAxis::Vertical;
    const Point position = vertical ? Point{0.0F, offset_} : Point{-offset_, 0.0F};
    content->SetBounds({position.x, position.y, size.width, size.height});
    content->SetClipRect({-position.x, -position.y, size.width, size.height});
}

Visual2DNode& CreateScrollView(Visual2DNode& parent, const Rect bounds, const ScrollAxis axis, std::string name)
{
    Visual2DNode& node = parent.CreateChild(std::move(name));
    node.SetBounds(bounds);
    node.AddComponent<RectangleCollider2DComponent>();
    static_cast<void>(node.AddComponent<ScrollViewComponent>(axis).Content());
    return node;
}

} // namespace PhantomCore

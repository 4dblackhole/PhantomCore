#include "Visual2D/Controls/Slider.h"

#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char RailName[] = "Slider.Rail";
    constexpr char FillName[] = "Slider.Fill";
    constexpr char KnobName[] = "Slider.Knob";
    constexpr char ValueName[] = "Slider.Value";

    void Fill(Visual2DNode& node, const Color color)
    {
        if (auto* sprite = node.GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(StateColors::Solid(color));
    }

    [[nodiscard]] Visual2DNode& Part(Visual2DNode& owner, const char* name)
    {
        for (const auto& child : owner.Children())
        {
            if (child->Name() == name)
                return *child;
        }
        return CreatePanel(owner, {}, name);
    }

    [[nodiscard]] std::wstring Written(const float value, const float step, const std::wstring& suffix)
    {
        const bool whole = step > 0.0F && step == std::floor(step);
        return (whole ? std::to_wstring(std::llround(value)) : std::format(L"{:g}", value)) + suffix;
    }
}

SliderComponent::SliderComponent(const SliderRange range, const float value, SliderStyle style)
    : range_(range), style_(std::move(style))
{
    value_ = Snap(value);
}

float SliderComponent::Value() const noexcept
{
    return value_;
}

float SliderComponent::Snap(const float value) const noexcept
{
    const float low = std::min(range_.minimum, range_.maximum), high = std::max(range_.minimum, range_.maximum);
    const float clamped = std::clamp(value, low, high);
    // The ends are always reachable, also when the range is no whole number of steps.
    if (range_.step <= 0.0F || clamped == low || clamped == high)
        return clamped;
    return std::clamp(low + std::round((clamped - low) / range_.step) * range_.step, low, high);
}

void SliderComponent::SetValue(const float value)
{
    value_ = Snap(value);
    Layout();
}

const SliderRange& SliderComponent::Range() const noexcept
{
    return range_;
}

void SliderComponent::SetRange(const SliderRange range)
{
    range_ = range;
    value_ = Snap(value_);
    Layout();
}

const SliderStyle& SliderComponent::Style() const noexcept
{
    return style_;
}

void SliderComponent::SetStyle(SliderStyle style)
{
    style_ = std::move(style);
    Layout();
}

bool SliderComponent::IsDragging() const noexcept
{
    return dragging_;
}

float SliderComponent::TrackWidth() const noexcept
{
    const float room = style_.valueWidth > 0.0F ? style_.valueGap + style_.valueWidth : 0.0F;
    return std::max(Owner().NodeSize().width - room, style_.knobWidth);
}

void SliderComponent::Layout()
{
    Visual2DNode& owner = Owner();
    const Size size = owner.NodeSize();
    laidOut_ = size;
    shownValue_ = value_;
    const float track = TrackWidth();
    const float span = range_.maximum - range_.minimum;
    const float ratio = span != 0.0F ? std::clamp((value_ - range_.minimum) / span, 0.0F, 1.0F) : 0.0F;
    const float knobLeft = (track - style_.knobWidth) * ratio;
    const float railBottom = (size.height - style_.railHeight) * 0.5F;
    Visual2DNode& rail = Part(owner, RailName);
    rail.SetBounds({0.0F, railBottom, track, style_.railHeight});
    Fill(rail, style_.rail);
    Visual2DNode& fill = Part(owner, FillName);
    fill.SetBounds({0.0F, railBottom, knobLeft + style_.knobWidth * 0.5F, style_.railHeight});
    fill.SetVisible(ratio > 0.0F);
    Fill(fill, style_.fill);
    Visual2DNode& knob = Part(owner, KnobName);
    knob.SetBounds({knobLeft, (size.height - style_.knobHeight) * 0.5F, style_.knobWidth, style_.knobHeight});
    Fill(knob, style_.knob);
    if (style_.valueWidth <= 0.0F)
        return;
    Visual2DNode* value = nullptr;
    for (const auto& child : owner.Children())
    {
        if (child->Name() == ValueName)
            value = child.get();
    }
    if (value == nullptr)
        value = &CreateLabel(owner, {}, L"", ValueName);
    value->SetBounds({track + style_.valueGap, 0.0F, style_.valueWidth, size.height});
    auto& text = *value->GetComponent<TextVisualComponent>();
    const std::wstring written = Written(value_, range_.step, style_.valueSuffix);
    if (text.Text() != written)
        text.SetText(written);
    text.SetFont(style_.valueText.fonts.For(written));
    text.SetFontSize(style_.valueText.size);
    text.SetFontWeight(style_.valueText.weight);
    text.SetTextColor(style_.valueText.color);
    text.SetHorizontalAlignment(TextAlignment::Trailing);
}

void SliderComponent::Update(double)
{
    const Size size = Owner().NodeSize();
    const bool resized = size.width != laidOut_.width || size.height != laidOut_.height;
    if (resized || shownValue_ != value_)
        Layout();
}

bool SliderComponent::HitTest(const Point localPosition) const noexcept
{
    const Size size = Owner().NodeSize();
    const bool insideX = localPosition.x >= 0.0F && localPosition.x <= TrackWidth();
    const bool insideY = localPosition.y >= 0.0F && localPosition.y <= size.height;
    return insideX && insideY;
}

void SliderComponent::MoveTo(const PointerEvent& event, std::vector<Action>& actions)
{
    const float travel = TrackWidth() - style_.knobWidth;
    const float ratio = travel > 0.0F
                            ? std::clamp((event.localPosition.x - style_.knobWidth * 0.5F) / travel, 0.0F, 1.0F)
                            : 0.0F;
    const float next = Snap(range_.minimum + ratio * (range_.maximum - range_.minimum));
    if (next == value_)
        return;
    value_ = next;
    Layout();
    actions.push_back(Action{Owner().Id(), Action::ValueChanged{value_}, event.timestampTicks});
}

void SliderComponent::OnPointerPress(const PointerEvent& event, std::vector<Action>& actions)
{
    if (event.Button() != PointerButton::Left || !Owner().IsEnabled())
        return;
    dragging_ = true;
    pressValue_ = value_;
    MoveTo(event, actions);
}

void SliderComponent::OnPointerMove(const PointerEvent& event, std::vector<Action>& actions)
{
    if (dragging_)
        MoveTo(event, actions);
}

void SliderComponent::OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions)
{
    if (event.Button() != PointerButton::Left || !dragging_)
        return;
    dragging_ = false;
    actions.push_back(Action{Owner().Id(), Action::ValueCommitted{value_}, event.timestampTicks});
}

// Only the state changes here; the next Update shows the value put back.
void SliderComponent::OnPressEnded() noexcept
{
    if (!dragging_)
        return;
    dragging_ = false;
    value_ = pressValue_;
    // Shown at once, so a screen that reads or saves right after sees the value put back.
    Layout();
}

Visual2DNode& CreateSlider(Visual2DNode& parent, const Rect bounds, const SliderRange range, const float value,
                           SliderStyle style, std::string name)
{
    Visual2DNode& node = CreatePanel(parent, bounds, std::move(name));
    if (auto* sprite = node.GetComponent<SpriteVisualComponent>())
        sprite->SetStyle(StateColors::Solid({0.0F, 0.0F, 0.0F, 0.0F}));
    // The component's own hit test is the track (no collider: the value after it takes no press).
    node.AddComponent<SliderComponent>(range, value, std::move(style)).Update(0.0);
    return node;
}

} // namespace PhantomCore

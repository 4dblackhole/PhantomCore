#include "Visual2D/Controls/Switch.h"

#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DWidgets.h"

#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char KnobName[] = "Switch.Knob";

    void Fill(Visual2DNode& node, const Color color)
    {
        if (auto* sprite = node.GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(StateColors::Solid(color));
    }
}

SwitchComponent::SwitchComponent(const bool on, SwitchStyle style) noexcept : style_(std::move(style)), on_(on)
{
}

bool SwitchComponent::IsOn() const noexcept
{
    return on_;
}

void SwitchComponent::SetOn(const bool on)
{
    on_ = on;
    Paint();
}

const SwitchStyle& SwitchComponent::Style() const noexcept
{
    return style_;
}

void SwitchComponent::SetStyle(SwitchStyle style)
{
    style_ = std::move(style);
    paintedOn_.reset();
    Paint();
}

void SwitchComponent::Paint()
{
    Visual2DNode& owner = Owner();
    const Size size = owner.NodeSize();
    const bool enabled = owner.IsEnabled();
    const Color track = on_ ? style_.on : style_.off;
    Fill(owner, enabled ? track : Color{track.red, track.green, track.blue, style_.disabledAlpha});
    if (auto* sprite = owner.GetComponent<SpriteVisualComponent>())
        sprite->SetCornerRadius(style_.cornerRadius);
    Visual2DNode* knob = nullptr;
    for (const auto& child : owner.Children())
    {
        if (knob_.has_value() && child->Id() == *knob_)
            knob = child.get();
    }
    if (knob == nullptr)
    {
        knob = &CreatePanel(owner, {}, KnobName);
        knob_ = knob->Id();
    }
    const float left = on_ ? size.width - style_.inset - style_.knobSize : style_.inset;
    knob->SetBounds({left, (size.height - style_.knobSize) * 0.5F, style_.knobSize, style_.knobSize});
    Fill(*knob, enabled ? style_.knob : style_.disabledKnob);
    if (auto* sprite = knob->GetComponent<SpriteVisualComponent>())
        sprite->SetCornerRadius(style_.cornerRadius);
    paintedOn_ = on_;
    paintedEnabled_ = enabled;
    paintedSize_ = size;
}

void SwitchComponent::Update(double)
{
    const Size size = Owner().NodeSize();
    const bool resized = size.width != paintedSize_.width || size.height != paintedSize_.height;
    if (resized || paintedOn_ != on_ || paintedEnabled_ != Owner().IsEnabled())
        Paint();
}

void SwitchComponent::OnPointerClick(const PointerEvent& event, std::vector<Action>& actions)
{
    if (event.Button() != PointerButton::Left || !Owner().IsEnabled())
        return;
    on_ = !on_;
    Paint();
    actions.push_back(Action{Owner().Id(), Action::ValueCommitted{on_ ? 1.0F : 0.0F}, event.timestampTicks});
}

Visual2DNode& CreateSwitch(Visual2DNode& parent, const Rect bounds, const bool on, SwitchStyle style, std::string name)
{
    Visual2DNode& node = CreatePanel(parent, bounds, std::move(name));
    node.AddComponent<RectangleCollider2DComponent>();
    node.AddComponent<PointerReceiverComponent>();
    node.AddComponent<SwitchComponent>(on, std::move(style)).Update(0.0);
    return node;
}

} // namespace PhantomCore

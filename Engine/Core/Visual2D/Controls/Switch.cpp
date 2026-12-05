#include "Visual2D/Controls/Switch.h"

#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char TrackName[] = "Switch.Track", KnobName[] = "Switch.Knob", CaptionName[] = "Switch.Caption";
    constexpr Color Clear{0.0F, 0.0F, 0.0F, 0.0F};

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

const std::wstring& SwitchComponent::Caption() const noexcept
{
    return caption_;
}

void SwitchComponent::SetCaption(std::wstring caption)
{
    caption_ = std::move(caption);
    Paint();
}

void SwitchComponent::SetStyle(SwitchStyle style)
{
    style_ = std::move(style);
    paintedOn_.reset();
    Paint();
}

Visual2DNode& SwitchComponent::Part(Visual2DNode& parent, std::optional<NodeId>& id, const char* const name,
                                    const bool label)
{
    for (const auto& child : parent.Children())
    {
        if (id.has_value() && child->Id() == *id)
            return *child;
    }
    Visual2DNode& made = label ? CreateLabel(parent, {}, L"", name) : CreatePanel(parent, {}, name);
    id = made.Id();
    return made;
}

void SwitchComponent::Paint()
{
    Visual2DNode& owner = Owner();
    const Size size = owner.NodeSize();
    const bool enabled = owner.IsEnabled();
    // The node is the press area; the track and the caption draw inside it.
    Fill(owner, Clear);
    const Size trackSize{style_.trackSize.width > 0.0F ? style_.trackSize.width : size.width,
                         style_.trackSize.height > 0.0F ? style_.trackSize.height : size.height};
    Visual2DNode& track = Part(owner, track_, TrackName, false);
    const float trackLeft = style_.captionAfterTrack ? 0.0F : size.width - trackSize.width;
    track.SetBounds({trackLeft, (size.height - trackSize.height) * 0.5F, trackSize.width, trackSize.height});
    const Color trackColour = on_ ? style_.on : style_.off;
    Fill(track, enabled ? trackColour : Color{trackColour.red, trackColour.green, trackColour.blue, style_.disabledAlpha});
    if (auto* sprite = track.GetComponent<SpriteVisualComponent>())
        sprite->SetCornerRadius(style_.cornerRadius);
    Visual2DNode& knob = Part(track, knob_, KnobName, false);
    const float left = on_ ? trackSize.width - style_.inset - style_.knobSize : style_.inset;
    knob.SetBounds({left, (trackSize.height - style_.knobSize) * 0.5F, style_.knobSize, style_.knobSize});
    Fill(knob, enabled ? style_.knob : style_.disabledKnob);
    if (auto* sprite = knob.GetComponent<SpriteVisualComponent>())
        sprite->SetCornerRadius(style_.cornerRadius);
    if (!caption_.empty() || captionNode_.has_value())
    {
        Visual2DNode& caption = Part(owner, captionNode_, CaptionName, true);
        const float room = std::max(0.0F, size.width - trackSize.width - style_.captionGap);
        const float captionLeft = style_.captionAfterTrack ? trackSize.width + style_.captionGap : 0.0F;
        caption.SetBounds({captionLeft, 0.0F, room, size.height});
        auto& text = *caption.GetComponent<TextVisualComponent>();
        text.SetFont(style_.caption.fonts.For(caption_));
        text.SetFontSize(style_.caption.size);
        text.SetFontWeight(style_.caption.weight);
        const Color colour = style_.caption.color;
        const Color dimmed{colour.red, colour.green, colour.blue, colour.alpha * style_.disabledAlpha};
        text.SetTextColor(enabled ? colour : style_.disabledCaption.value_or(dimmed));
        text.SetText(caption_);
    }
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

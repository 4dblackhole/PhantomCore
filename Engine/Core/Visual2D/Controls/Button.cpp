#include "Visual2D/Controls/Button.h"

#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char IconName[] = "Button.Icon";
    constexpr char UnderlineName[] = "Button.Underline";
    // The underline stands above the frame's own text.
    constexpr std::int32_t PartAbove = 1;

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

    [[nodiscard]] Visual2DNode& EnsurePart(Visual2DNode& owner, std::optional<NodeId>& id, const char* name)
    {
        if (Visual2DNode* found = FindChild(owner, id))
            return *found;
        Visual2DNode& part = CreatePanel(owner, {}, name);
        id = part.Id();
        return part;
    }

    void DropPart(Visual2DNode& owner, std::optional<NodeId>& id) noexcept
    {
        if (id.has_value())
            static_cast<void>(owner.RemoveChild(*id));
        id.reset();
    }
}

ButtonStyleComponent::ButtonStyleComponent(ButtonStyle style) noexcept : style_(std::move(style))
{
}

const ButtonStyle& ButtonStyleComponent::Style() const noexcept
{
    return style_;
}

void ButtonStyleComponent::SetStyle(ButtonStyle style)
{
    style_ = std::move(style);
    laidOut_.reset();
    painted_.reset();
    paintedText_.clear();
}

ControlState ButtonStyleComponent::PaintedState() const noexcept
{
    return painted_.value_or(ControlState::Normal);
}

void ButtonStyleComponent::Layout()
{
    Visual2DNode& owner = Owner();
    const Size size = owner.NodeSize();
    laidOut_ = size;
    // The node's Sprite shows the frame in the node's own state.
    PaintFill(owner, style_.frame);
    // Nothing to place until the button has a size.
    if (size.width <= 0.0F || size.height <= 0.0F)
        return;
    float textLeft = 0.0F;
    if (style_.icon)
    {
        Visual2DNode& icon = EnsurePart(owner, icon_, IconName);
        icon.SetBounds({style_.padding, (size.height - style_.iconSize) * 0.5F, style_.iconSize, style_.iconSize});
        if (auto* sprite = icon.GetComponent<SpriteVisualComponent>())
        {
            StateColors look = StateColors::Solid({1.0F, 1.0F, 1.0F, 1.0F});
            look.normalImage = look.hoveredImage = look.pressedImage = look.disabledImage = style_.icon;
            sprite->SetStyle(look);
        }
        textLeft = style_.padding + style_.iconSize + style_.iconGap;
    }
    else
        DropPart(owner, icon_);
    if (style_.underlineHeight > 0.0F)
    {
        Visual2DNode& line = EnsurePart(owner, underline_, UnderlineName);
        line.SetZIndex(PartAbove);
        line.SetBounds({0.0F, 0.0F, size.width, std::min(style_.underlineHeight, size.height)});
    }
    else
        DropPart(owner, underline_);
    if (auto* text = owner.GetComponent<TextVisualComponent>())
    {
        text->SetHorizontalAlignment(style_.alignment);
        text->SetContentBounds({textLeft, 0.0F, std::max(size.width - textLeft, 1.0F), size.height});
    }
}

void ButtonStyleComponent::Paint(const ControlState state)
{
    painted_ = state;
    Visual2DNode& owner = Owner();
    // The underline is a part of the button: it shows the button's state, not its own.
    if (Visual2DNode* line = FindChild(owner, underline_))
        PaintFill(*line, style_.underline, state);
    if (Visual2DNode* icon = FindChild(owner, icon_))
    {
        if (auto* sprite = icon->GetComponent<SpriteVisualComponent>())
            sprite->SetTint(state == ControlState::Disabled ? style_.disabledText : style_.iconTint);
    }
    if (auto* text = owner.GetComponent<TextVisualComponent>())
        text->SetTextColor(state == ControlState::Disabled ? style_.disabledText : style_.text.color);
}

void ButtonStyleComponent::Update(double)
{
    Visual2DNode& owner = Owner();
    const Size size = owner.NodeSize();
    const bool resized = laidOut_.has_value() && (size.width != laidOut_->width || size.height != laidOut_->height);
    if (!laidOut_.has_value() || resized)
    {
        Layout();
        painted_.reset();
    }
    if (auto* text = owner.GetComponent<TextVisualComponent>())
    {
        // A new text may need the other face of the set (a Hangul caption after a Latin one).
        if (const std::wstring_view shown = text->Text(); shown != paintedText_)
        {
            paintedText_.assign(shown);
            text->SetFont(style_.text.fonts.For(shown));
            text->SetFontSize(style_.text.size);
            text->SetFontWeight(style_.text.weight);
            painted_.reset();
        }
    }
    const ControlState state = ControlStateOf(owner);
    if (painted_ != state)
        Paint(state);
}

Visual2DNode& CreateButton(Visual2DNode& parent, const Rect bounds, std::wstring text, ButtonStyle style,
                           std::string name)
{
    Visual2DNode& node = CreateButton(parent, bounds, std::move(text), std::move(name));
    node.AddComponent<ButtonStyleComponent>(std::move(style)).Update(0.0);
    return node;
}

} // namespace PhantomCore

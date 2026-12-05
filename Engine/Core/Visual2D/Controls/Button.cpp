#include "Visual2D/Controls/Button.h"

#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <cmath>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char IconName[] = "Button.Icon";
    constexpr char FillName[] = "Button.Fill";
    constexpr char LeftEndName[] = "Button.LeftEnd";
    constexpr char RightEndName[] = "Button.RightEnd";
    constexpr char TextName[] = "Button.Text";
    constexpr char UnderlineName[] = "Button.Underline";
    // The shown text sits above the slanted fill and ends.
    constexpr std::int32_t TextAbove = 1;
    constexpr char EndFillName[] = "Fill";
    constexpr Color Clear{0.0F, 0.0F, 0.0F, 0.0F};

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

    void Fill(Visual2DNode& node, const Color color)
    {
        if (auto* sprite = node.GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(StateColors::Solid(color));
    }

    // One slanted end: a large square turned so one edge runs along the slant, clipped by the end's box. The left
    // end fills below its diagonal, the right end above it.
    void PlaceEnd(Visual2DNode& end, Visual2DNode& square, const float cut, const float height, const bool leftEnd)
    {
        end.SetClipRect({0.0F, 0.0F, cut, height});
        const float length = std::hypot(cut, height), side = length * 2.0F;
        const float direction = leftEnd ? 1.0F : -1.0F;
        const Point normal{direction * height / length, -direction * cut / length};
        square.SetPivot({0.5F, 0.5F});
        square.SetSize({side, side});
        square.SetPosition({cut * 0.5F + normal.x * side * 0.5F, height * 0.5F + normal.y * side * 0.5F});
        square.Transform().SetRotationRollPitchYaw(0.0F, 0.0F, std::atan2(height, cut));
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
    laidOut_ = {};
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
        line.SetZIndex(TextAbove);
        line.SetBounds({0.0F, 0.0F, size.width, std::min(style_.underlineHeight, size.height)});
    }
    else
        DropPart(owner, underline_);
    const Rect textArea{textLeft, 0.0F, std::max(size.width - textLeft, 1.0F), size.height};
    if (auto* text = owner.GetComponent<TextVisualComponent>())
    {
        text->SetHorizontalAlignment(style_.alignment);
        text->SetContentBounds(textArea);
    }
    auto* sprite = owner.GetComponent<SpriteVisualComponent>();
    if (style_.slant <= 0.0F)
    {
        DropPart(owner, fill_);
        DropPart(owner, leftEnd_);
        DropPart(owner, rightEnd_);
        DropPart(owner, text_);
        if (sprite != nullptr)
        {
            sprite->SetStyle(style_.frame);
            sprite->SetCornerRadius(style_.cornerRadius);
        }
        return;
    }
    // A slanted button paints its own parts; the node's Sprite stays clear.
    if (sprite != nullptr)
        sprite->SetStyle(StateColors::Solid(Clear));
    const float cut = std::min(style_.slant, size.width * 0.5F);
    EnsurePart(owner, fill_, FillName).SetBounds({cut, 0.0F, std::max(size.width - cut * 2.0F, 0.0F), size.height});
    Visual2DNode& left = EnsurePart(owner, leftEnd_, LeftEndName);
    Visual2DNode& right = EnsurePart(owner, rightEnd_, RightEndName);
    left.SetBounds({0.0F, 0.0F, cut, size.height});
    right.SetBounds({size.width - cut, 0.0F, cut, size.height});
    for (Visual2DNode* end : {&left, &right})
    {
        Fill(*end, Clear);
        Visual2DNode* square = nullptr;
        for (const auto& child : end->Children())
            square = child.get();
        if (square == nullptr)
            square = &CreatePanel(*end, {}, EndFillName);
        PlaceEnd(*end, *square, cut, size.height, end == &left);
    }
    const bool made = !FindChild(owner, text_);
    Visual2DNode& shown = made ? CreateLabel(owner, {}, L"", TextName) : *FindChild(owner, text_);
    text_ = shown.Id();
    shown.SetZIndex(TextAbove);
    shown.SetBounds({0.0F, 0.0F, size.width, size.height});
    if (auto* text = shown.GetComponent<TextVisualComponent>())
    {
        text->SetHorizontalAlignment(style_.alignment);
        text->SetContentBounds(textArea);
    }
    if (const auto* source = owner.GetComponent<TextVisualComponent>())
        ShowText(*source);
}

void ButtonStyleComponent::ShowText(const TextVisualComponent& source)
{
    Visual2DNode* shown = FindChild(Owner(), text_);
    auto* text = shown != nullptr ? shown->GetComponent<TextVisualComponent>() : nullptr;
    if (text == nullptr)
        return;
    if (text->Text() != source.Text())
        text->SetText(std::wstring(source.Text()));
    text->SetFont(source.Font());
    text->SetFontSize(source.FontSize());
    text->SetFontWeight(source.FontWeight());
}

void ButtonStyleComponent::Paint(const ControlState state)
{
    painted_ = state;
    Visual2DNode& owner = Owner();
    const Color frame = style_.frame.ColorFor(state);
    if (Visual2DNode* fill = FindChild(owner, fill_))
        Fill(*fill, frame);
    for (const std::optional<NodeId> end : {leftEnd_, rightEnd_})
    {
        if (Visual2DNode* node = FindChild(owner, end))
        {
            for (const auto& child : node->Children())
                Fill(*child, frame);
        }
    }
    if (Visual2DNode* line = FindChild(owner, underline_))
        Fill(*line, style_.underline.ColorFor(state));
    if (Visual2DNode* icon = FindChild(owner, icon_))
    {
        if (auto* sprite = icon->GetComponent<SpriteVisualComponent>())
            sprite->SetTint(state == ControlState::Disabled ? style_.disabledText : style_.iconTint);
    }
    const Color textColor = state == ControlState::Disabled ? style_.disabledText : style_.text.color;
    Visual2DNode* shown = FindChild(owner, text_);
    if (auto* text = owner.GetComponent<TextVisualComponent>())
        text->SetTextColor(shown != nullptr ? Clear : textColor);
    if (auto* text = shown != nullptr ? shown->GetComponent<TextVisualComponent>() : nullptr)
        text->SetTextColor(textColor);
}

void ButtonStyleComponent::Update(double)
{
    Visual2DNode& owner = Owner();
    const Size size = owner.NodeSize();
    if (size.width != laidOut_.width || size.height != laidOut_.height)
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
            ShowText(*text);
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

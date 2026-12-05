#include "Visual2D/Controls/ControlStyle.h"

#include "Visual2D/Visual2DComponents.h"


namespace PhantomCore
{
ControlState ControlStateOf(const Visual2DNode& node, const bool focused) noexcept
{
    if (!node.IsEnabled())
        return ControlState::Disabled;
    if (node.IsPressed())
        return ControlState::Pressed;
    if (focused)
        return ControlState::Focused;
    return node.IsHovered() ? ControlState::Hovered : ControlState::Normal;
}

Color StateColors::ColorFor(const ControlState state) const noexcept
{
    if (state == ControlState::Disabled)
        return disabled;
    if (state == ControlState::Pressed)
        return pressed;
    if (state == ControlState::Focused)
        return focused.value_or(normal);
    return state == ControlState::Hovered ? hovered : normal;
}

ImageHandle StateColors::ImageFor(const ControlState state) const noexcept
{
    if (state == ControlState::Disabled)
        return disabledImage;
    if (state == ControlState::Pressed)
        return pressedImage;
    if (state == ControlState::Focused)
        return focusedImage ? focusedImage : normalImage;
    return state == ControlState::Hovered ? hoveredImage : normalImage;
}

VisualStyle StateColors::Fixed(const ControlState state) const noexcept
{
    const Color color = ColorFor(state);
    const ImageHandle image = ImageFor(state);
    return {color, color, color, color, image, image, image, image};
}

StateColors StateColors::Solid(const Color color) noexcept
{
    StateColors colors;
    colors.normal = colors.hovered = colors.pressed = colors.disabled = color;
    return colors;
}

ImageHandle ControlFill::ImageFor(const ControlState state) const noexcept
{
    const ImageHandle image = states.ImageFor(state);
    return image ? image : states.normalImage;
}

VisualStyle ControlFill::SpriteStyle() const noexcept
{
    return {states.normal,
            states.hovered,
            states.pressed,
            states.disabled,
            ImageFor(ControlState::Normal),
            ImageFor(ControlState::Hovered),
            ImageFor(ControlState::Pressed),
            ImageFor(ControlState::Disabled)};
}

VisualStyle ControlFill::Fixed(const ControlState state) const noexcept
{
    const Color color = states.ColorFor(state);
    const ImageHandle image = ImageFor(state);
    return {color, color, color, color, image, image, image, image};
}

ControlFill ControlFill::Solid(const Color color) noexcept
{
    return {StateColors::Solid(color), {}, 0.0F};
}

namespace
{
    void Apply(Visual2DNode& node, const ControlFill& fill, const VisualStyle& style)
    {
        auto* sprite = node.GetComponent<SpriteVisualComponent>();
        if (sprite == nullptr)
            return;
        sprite->SetStyle(style);
        sprite->SetSlices(fill.slices);
        sprite->SetCornerRadius(fill.cornerRadius);
    }
}

void PaintFill(Visual2DNode& node, const ControlFill& fill)
{
    Apply(node, fill, fill.SpriteStyle());
}

void PaintFill(Visual2DNode& node, const ControlFill& fill, const ControlState state)
{
    Apply(node, fill, fill.Fixed(state));
}

} // namespace PhantomCore

#pragma once

// What every engine control shares: its state, the colours and images of each state, and how its text looks.

#include "Visual2D/Visual2DNode.h"

#include <cstdint>
#include <optional>


namespace PhantomCore
{
// The look a control has now. One wins when several hold: Disabled, then Pressed, then Focused, then Hovered.
enum class ControlState : std::uint8_t
{
    Normal,
    Hovered,
    Pressed,
    Focused,
    Disabled,
};

// The state of node (its enabled, pressed and hovered marks), focused when the control has the keyboard.
[[nodiscard]] ControlState ControlStateOf(const Visual2DNode& node, bool focused = false) noexcept;

// The colour and image of each state. A Sprite takes it as its VisualStyle (it has no focus of its own); a control
// that knows its focus paints focused, which is normal when empty.
struct StateColors : VisualStyle
{
    std::optional<Color> focused;
    ImageHandle focusedImage{};

    [[nodiscard]] Color ColorFor(ControlState state) const noexcept;
    [[nodiscard]] ImageHandle ImageFor(ControlState state) const noexcept;
    // Every Sprite state showing state's colour and image, for a part a control paints by state itself.
    [[nodiscard]] VisualStyle Fixed(ControlState state) const noexcept;
    // One colour in every state.
    [[nodiscard]] static StateColors Solid(Color color) noexcept;
};

// How a control's text looks; fonts picks the face for each text.
struct ControlTextStyle
{
    TextFontSet fonts;
    float size{18.0F};
    // OpenType weight, 1..999.
    std::uint16_t weight{400};
    Color color{1.0F, 1.0F, 1.0F, 1.0F};
};

} // namespace PhantomCore

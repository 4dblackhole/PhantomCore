#pragma once

// How a button looks: its frame and text in each state and an icon before the text. A shaped frame (slanted ends) is
// an image in slices, not code; the press area is always the node's rectangle. The button itself (a click on release
// over it reports Clicked) is CreateButton's; this paints it.

#include "Visual2D/Controls/ControlStyle.h"

#include <optional>
#include <string>


namespace PhantomCore
{
class TextVisualComponent;

struct ButtonStyle
{
    // The frame in each state: the node's Sprite.
    ControlFill frame{StateColors{}, {}, 2.0F};
    ControlTextStyle text{};
    // The text of a disabled button.
    Color disabledText{1.0F, 1.0F, 1.0F, 0.45F};
    // An icon before the text, tinted; none while the image is empty. The text then starts after it.
    ImageHandle icon{};
    float iconSize{18.0F};
    float iconGap{8.0F};
    Color iconTint{1.0F, 1.0F, 1.0F, 1.0F};
    // Room before the icon or the text and after the text (a frame with slanted ends gives the text room past them).
    float padding{16.0F};
    TextAlignment alignment{TextAlignment::Center};
    // A line along the bottom edge in each state (a flat dialog button's underline); none while 0 high.
    ControlFill underline{};
    float underlineHeight{0.0F};
};

// Paints its node, a button from CreateButton, with a ButtonStyle as the node's state changes: hovered, pressed
// (held, also while the pointer is outside, which then releases without a click) and disabled (no press reaches it).
class ButtonStyleComponent final : public Visual2DComponent
{
public:
    explicit ButtonStyleComponent(ButtonStyle style = {}) noexcept;

    [[nodiscard]] const ButtonStyle& Style() const noexcept;
    void SetStyle(ButtonStyle style);
    // The look shown now.
    [[nodiscard]] ControlState PaintedState() const noexcept;

    void Update(double elapsedSeconds) override;

private:
    // Gives the frame its fill and places the parts a style needs (icon, underline) for the node's size.
    void Layout();
    void Paint(ControlState state);

    ButtonStyle style_;
    std::optional<NodeId> icon_;
    std::optional<NodeId> underline_;
    std::optional<ControlState> painted_;
    std::wstring paintedText_;
    // The size of the last layout; none after a new style, so even a node without a size takes it at once.
    std::optional<Size> laidOut_;
};

// A button (CreateButton: Sprite, collider, text, a Clicked on release over it) painted with style.
[[nodiscard]] Visual2DNode& CreateButton(Visual2DNode& parent, Rect bounds, std::wstring text, ButtonStyle style,
                                         std::string name = "Button");

} // namespace PhantomCore

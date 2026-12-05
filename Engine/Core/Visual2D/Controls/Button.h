#pragma once

// How a button looks: its frame and text in each state, an icon before the text and slanted ends. The button
// itself (a click on release over it reports Clicked) is CreateButton's; this paints it.

#include "Visual2D/Controls/ControlStyle.h"

#include <optional>
#include <string>


namespace PhantomCore
{
class TextVisualComponent;

struct ButtonStyle
{
    // The frame in each state (the node's Sprite, or the fill of a slanted button).
    StateColors frame{};
    ControlTextStyle text{};
    // The text of a disabled button.
    Color disabledText{1.0F, 1.0F, 1.0F, 0.45F};
    float cornerRadius{2.0F};
    // Each end is cut this wide, slanting up to the right (a parallelogram); 0 for a box.
    float slant{0.0F};
    // An icon before the text, tinted; none while the image is empty. The text then starts after it.
    ImageHandle icon{};
    float iconSize{18.0F};
    float iconGap{8.0F};
    Color iconTint{1.0F, 1.0F, 1.0F, 1.0F};
    // Room before the icon or the text and after the text.
    float padding{16.0F};
    TextAlignment alignment{TextAlignment::Center};
    // A line along the bottom edge in each state (a flat dialog button's underline); none while 0 high.
    StateColors underline{};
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
    // Builds the parts a style needs (icon, slanted fill) and places them for the node's size.
    void Layout();
    void Paint(ControlState state);
    // A slanted button draws its text in a child above the fill (a node's own text draws under its children): the
    // node's text stays the one to set and read, and the child shows it.
    void ShowText(const TextVisualComponent& source);

    ButtonStyle style_;
    std::optional<NodeId> icon_;
    std::optional<NodeId> fill_;
    std::optional<NodeId> leftEnd_;
    std::optional<NodeId> rightEnd_;
    std::optional<NodeId> text_;
    std::optional<NodeId> underline_;
    std::optional<ControlState> painted_;
    std::wstring paintedText_;
    Size laidOut_{};
};

// A button (CreateButton: Sprite, collider, text, a Clicked on release over it) painted with style.
[[nodiscard]] Visual2DNode& CreateButton(Visual2DNode& parent, Rect bounds, std::wstring text, ButtonStyle style,
                                         std::string name = "Button");

} // namespace PhantomCore

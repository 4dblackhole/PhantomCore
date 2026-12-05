#pragma once

// An on/off switch: a track and a knob at its left (off) or right (on).

#include "Visual2D/Controls/ControlStyle.h"

#include <optional>
#include <string>


namespace PhantomCore
{
struct SwitchStyle
{
    // The track, on and off; a disabled switch draws it at disabledAlpha.
    Color on{0.122F, 0.298F, 0.6F, 1.0F};
    Color off{0.498F, 0.592F, 0.690F, 1.0F};
    float disabledAlpha{0.4F};
    Color knob{1.0F, 1.0F, 1.0F, 1.0F};
    Color disabledKnob{1.0F, 1.0F, 1.0F, 0.7F};
    // The knob's side and its room from the track's edges.
    float knobSize{18.0F};
    float inset{3.0F};
    float cornerRadius{2.0F};
};

// A click on an enabled switch turns it over and reports ValueCommitted (1 on, 0 off) from its node. SetOn changes
// it without an action. A disabled switch takes no click.
class SwitchComponent final : public Visual2DComponent
{
public:
    explicit SwitchComponent(bool on = false, SwitchStyle style = {}) noexcept;

    [[nodiscard]] bool IsOn() const noexcept;
    void SetOn(bool on);
    [[nodiscard]] const SwitchStyle& Style() const noexcept;
    void SetStyle(SwitchStyle style);

    void Update(double elapsedSeconds) override;
    void OnPointerClick(const PointerEvent& event, std::vector<Action>& actions) override;

private:
    void Paint();

    SwitchStyle style_;
    std::optional<NodeId> knob_;
    bool on_{};
    // What is painted: on, enabled and the size, so a change paints again.
    std::optional<bool> paintedOn_;
    bool paintedEnabled_{};
    Size paintedSize_{};
};

[[nodiscard]] Visual2DNode& CreateSwitch(Visual2DNode& parent, Rect bounds, bool on = false, SwitchStyle style = {},
                                         std::string name = "Switch");

} // namespace PhantomCore

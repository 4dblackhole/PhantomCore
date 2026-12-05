#pragma once

// An on/off switch: a track and a knob at its left (off) or right (on), with an optional caption beside the track.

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
    // The track at the node's right end (left end with captionAfterTrack), centred on its height; a zero side takes
    // the node's.
    Size trackSize{};
    // The caption in the rest of the node, centred on its height: before the track, or after it with
    // captionAfterTrack; captionGap apart from the track.
    ControlTextStyle caption{};
    bool captionAfterTrack{false};
    float captionGap{0.0F};
    // The caption's colour while the switch is disabled; none draws caption.color at disabledAlpha.
    std::optional<Color> disabledCaption;
};

// A click anywhere on an enabled switch's node (the caption too) turns it over and reports ValueCommitted (1 on, 0 off)
// from its node. SetOn changes it without an action. A disabled switch takes no click.
class SwitchComponent final : public Visual2DComponent
{
public:
    explicit SwitchComponent(bool on = false, SwitchStyle style = {}) noexcept;

    [[nodiscard]] bool IsOn() const noexcept;
    void SetOn(bool on);
    [[nodiscard]] const std::wstring& Caption() const noexcept;
    void SetCaption(std::wstring caption);
    [[nodiscard]] const SwitchStyle& Style() const noexcept;
    void SetStyle(SwitchStyle style);

    void Update(double elapsedSeconds) override;
    void OnPointerClick(const PointerEvent& event, std::vector<Action>& actions) override;

private:
    void Paint();
    // The child of parent that id names, made (a label or a panel named name) when it is not there yet: the track and
    // the caption lie on the switch's node, the knob on the track.
    [[nodiscard]] Visual2DNode& Part(Visual2DNode& parent, std::optional<NodeId>& id, const char* name, bool label);

    SwitchStyle style_;
    std::wstring caption_;
    std::optional<NodeId> track_, knob_, captionNode_;
    bool on_{};
    // What is painted: on, enabled and the size, so a change paints again.
    std::optional<bool> paintedOn_;
    bool paintedEnabled_{};
    Size paintedSize_{};
};

[[nodiscard]] Visual2DNode& CreateSwitch(Visual2DNode& parent, Rect bounds, bool on = false, SwitchStyle style = {},
                                         std::string name = "Switch");

} // namespace PhantomCore

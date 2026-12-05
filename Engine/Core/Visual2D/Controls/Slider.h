#pragma once

// A value in a range, set by pressing or dragging along a track: a rail, a fill up to the knob, the knob and an
// optional place for the value written after the track. The rail, the fill and the knob are each a colour or an image
// (ControlFill) in the slider's state; the press area is the whole track whatever they look like.

#include "Visual2D/Controls/ControlStyle.h"

#include <optional>
#include <string>


namespace PhantomCore
{
struct SliderRange
{
    float minimum{0.0F};
    float maximum{1.0F};
    // Values snap to minimum + n * step; 0 for any value.
    float step{0.0F};
};

struct SliderStyle
{
    // The rail along the whole track and the fill from its start to the knob's middle, both railHeight high and drawn
    // in slices when their images have them (the ends keep their shape; a fill shorter than both ends shrinks them).
    ControlFill rail{ControlFill::Solid({1.0F, 1.0F, 1.0F, 0.25F})};
    float railHeight{6.0F};
    ControlFill fill{ControlFill::Solid({1.0F, 1.0F, 1.0F, 1.0F})};
    // The knob, drawn whole (never in slices), knobSize large. A zero axis takes the knob image's own size on that
    // axis (knob.slices.source), and DefaultKnobSize's without an image size.
    static constexpr Size DefaultKnobSize{10.0F, 22.0F};
    ControlFill knob{ControlFill::Solid({1.0F, 1.0F, 1.0F, 1.0F})};
    Size knobSize{DefaultKnobSize};
    // The value after the track, written whole when the step is whole and with suffix after it; no value place
    // while valueWidth is 0.
    float valueWidth{0.0F};
    float valueGap{8.0F};
    ControlTextStyle valueText{};
    std::wstring valueSuffix;
};

// A press on the track moves the value under the pointer and starts a drag that follows it, also past the track's
// ends (the value stops at the range's ends), until release. While dragging, each change reports ValueChanged; the
// release reports ValueCommitted once. A drag that ends another way (the input router's Reset, the slider hidden or
// disabled) puts the value back as it was at the press and reports nothing. SetValue reports nothing.
class SliderComponent final : public Visual2DComponent
{
public:
    explicit SliderComponent(SliderRange range = {}, float value = 0.0F, SliderStyle style = {});

    [[nodiscard]] float Value() const noexcept;
    // Clamped to the range and snapped to the step.
    void SetValue(float value);
    [[nodiscard]] const SliderRange& Range() const noexcept;
    void SetRange(SliderRange range);
    [[nodiscard]] const SliderStyle& Style() const noexcept;
    void SetStyle(SliderStyle style);
    [[nodiscard]] bool IsDragging() const noexcept;

    void Update(double elapsedSeconds) override;
    // Only the track takes the pointer, not the value after it.
    [[nodiscard]] bool HitTest(Point localPosition) const noexcept override;
    void OnPointerPress(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerMove(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPressEnded() noexcept override;

private:
    [[nodiscard]] float Snap(float value) const noexcept;
    [[nodiscard]] float TrackWidth() const noexcept;
    [[nodiscard]] Size KnobSize() const noexcept;
    void MoveTo(const PointerEvent& event, std::vector<Action>& actions);
    void Layout();
    // Shows the rail, the fill and the knob in state, the slider's (dragging is pressed).
    void Paint(ControlState state);

    SliderRange range_;
    SliderStyle style_;
    float value_{};
    // The value at the press, put back when the drag ends without a release.
    float pressValue_{};
    bool dragging_{};
    std::optional<float> shownValue_;
    std::optional<ControlState> painted_;
    Size laidOut_{};
};

[[nodiscard]] Visual2DNode& CreateSlider(Visual2DNode& parent, Rect bounds, SliderRange range, float value,
                                         SliderStyle style = {}, std::string name = "Slider");

} // namespace PhantomCore

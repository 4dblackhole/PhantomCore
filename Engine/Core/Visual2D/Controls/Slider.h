#pragma once

// A value in a range, set by pressing or dragging along a track: a rail, a fill up to the knob, the knob and an
// optional place for the value written after the track.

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
    Color rail{1.0F, 1.0F, 1.0F, 0.25F};
    float railHeight{6.0F};
    Color fill{1.0F, 1.0F, 1.0F, 1.0F};
    Color knob{1.0F, 1.0F, 1.0F, 1.0F};
    float knobWidth{10.0F};
    float knobHeight{22.0F};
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
    void MoveTo(const PointerEvent& event, std::vector<Action>& actions);
    void Layout();

    SliderRange range_;
    SliderStyle style_;
    float value_{};
    // The value at the press, put back when the drag ends without a release.
    float pressValue_{};
    bool dragging_{};
    std::optional<float> shownValue_;
    Size laidOut_{};
};

[[nodiscard]] Visual2DNode& CreateSlider(Visual2DNode& parent, Rect bounds, SliderRange range, float value,
                                         SliderStyle style = {}, std::string name = "Slider");

} // namespace PhantomCore

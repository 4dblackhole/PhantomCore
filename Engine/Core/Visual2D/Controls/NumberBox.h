#pragma once

// A number in a box: a drag along the box, a wheel notch or Up/Down moves it by a step, and a click opens it for
// typing. An optional caption stands before the box and an optional unit after it. The value is a double kept within
// a range and rounded to a number of places after the point, so the same box holds an integer (0 places) or a real
// number (a step such as 0.05 with 2 places).

#include "Visual2D/Controls/ControlStyle.h"
#include "Visual2D/Visual2DTextField.h"

#include <optional>
#include <string>


namespace PhantomCore
{
struct NumberBoxRange
{
    // The ends, rounded to the places like the value; within Limit(decimals) of 0, so the value has at most
    // MaximumDigits digits with its places: a double holds them exactly, the box shows them as they are and its text
    // fits.
    double minimum{0.0};
    double maximum{100.0};
    // What one tick adds or takes: a drag of NumberBoxStyle::pixelsPerStep, one wheel notch, one Up or Down. It moves
    // the value from where it is (2.33 + 0.05 is 2.38), not to multiples of the step as a slider does; give a
    // multiple of the last place (0.05 with 2 places), or the rounding takes part of it.
    double step{1.0};
    // Places after the point the value keeps and the box shows; 0 for whole numbers. At most MaximumDecimals.
    int decimals{0};
    static constexpr int MaximumDecimals{6};
    static constexpr int MaximumDigits{15};
    // 10^(MaximumDigits - decimals): 1e15 for whole numbers, 1e9 with 6 places.
    [[nodiscard]] static double Limit(int decimals) noexcept;
};

struct NumberBoxStyle
{
    // The box's frame in the box's state (hovered, pressed, focused while it has the keyboard, disabled).
    ControlFill frame{ControlFill::Solid({0.12F, 0.12F, 0.14F, 1.0F})};
    // The text, caret and selection in the box, from the left padding like any text field; its frame is not drawn
    // (the box's frame is).
    TextFieldStyle field{};
    // The caption at the node's left, captionWidth wide and captionGap before the box; none while captionWidth is 0.
    ControlTextStyle caption{};
    float captionWidth{0.0F};
    float captionGap{8.0F};
    // The box's width; 0 takes the room the caption and the unit leave.
    float boxWidth{0.0F};
    // The unit after the box, unitGap from it, in the rest of the node; none while unit is empty.
    ControlTextStyle unitText{};
    float unitGap{8.0F};
    std::wstring unit;
    // A press that moves dragThreshold Canvas units sideways becomes a drag; each pixelsPerStep moved is a tick.
    float pixelsPerStep{4.0F};
    float dragThreshold{4.0F};
};

// The text of value with decimals places ("12", "1.25"); never "-0".
[[nodiscard]] std::wstring FormatNumber(double value, int decimals);
// value rounded half away from zero to decimals places, by its shortest decimal text (1.005 is 1.01 with 2 places,
// although the double is a little below 1.005).
[[nodiscard]] double RoundToPlaces(double value, int decimals);
// The number in text (digits, an optional leading '-', an optional '.'), or none.
[[nodiscard]] std::optional<double> ParseNumber(std::wstring_view text);

// Reports from its node, with the value: ValueChanged while a drag moves it and ValueCommitted once at the release;
// ValueCommitted for a wheel notch, Up or Down, and for typed text that Enter or the lost focus takes (only when the
// value changed). SetValue reports nothing.
// - Drag: a press on the box that moves dragThreshold sideways sets the value from the press's value plus a step per
//   pixelsPerStep moved, within the range. The release gives the keyboard up. A drag that ends without a release
//   (hidden, disabled, the input router reset, Escape) puts the value back and reports nothing.
// - Typing: a press that does not move that far is a click; the box takes the keyboard and its text is edited as in a
//   text field (digits, '-' and '.'; typed and pasted alike). Enter or a lost focus takes the text: a number is
//   rounded to the places and kept within the range (1.5 is 2 in a whole-number box, -5 is 0 in [0, 100]); text that
//   is no number shows the value again. Escape shows the value again and gives the keyboard up. Enter or a lost
//   focus in a drag ends the drag as a cancel does and then takes the text typed before it.
// - Wheel and Up/Down: only while the box has the keyboard (so a wheel over a box in a list scrolls the list).
// A disabled box takes no input, nor the wheel.
class NumberBoxComponent final : public Visual2DComponent
{
public:
    explicit NumberBoxComponent(NumberBoxRange range = {}, double value = 0.0, NumberBoxStyle style = {});

    [[nodiscard]] double Value() const noexcept;
    // Kept within the range and rounded to its places; the box shows it at once, also while it is being typed in.
    void SetValue(double value);
    [[nodiscard]] const NumberBoxRange& Range() const noexcept;
    // The value is kept within the new range and rounded to its places.
    void SetRange(NumberBoxRange range);
    [[nodiscard]] const NumberBoxStyle& Style() const noexcept;
    void SetStyle(NumberBoxStyle style);
    [[nodiscard]] const std::wstring& Caption() const noexcept;
    void SetCaption(std::wstring caption);
    [[nodiscard]] bool IsDragging() const noexcept;
    // Whether the box has the keyboard (typing, or wheel and Up/Down steps).
    [[nodiscard]] bool IsEditing() const noexcept;
    // The box's text as shown, the typed text while it is being edited.
    [[nodiscard]] std::wstring_view Text() const;
    // Gives the keyboard up in the next keyboard turn, keeping typed text as Enter would; nothing without the keyboard.
    void ReleaseFocus() noexcept;

    void Update(double elapsedSeconds) override;
    // Only the box takes the pointer, not the caption or the unit.
    [[nodiscard]] bool HitTest(Point localPosition) const noexcept override;
    void OnPointerPress(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerMove(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerWheel(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPressEnded() noexcept override;
    [[nodiscard]] bool UsesWheel() const noexcept override;
    [[nodiscard]] bool AcceptsKeyboardFocus() const noexcept override;
    [[nodiscard]] bool ComposesText() const noexcept override;
    void OnKeyboardFocusGained(KeyboardContext& context, std::vector<Action>& actions) override;
    void OnKeyboardFocusLost(bool commitComposition, KeyboardContext& context, std::vector<Action>& actions) override;
    void OnKeyboardTurn(KeyboardContext& context, std::vector<Action>& actions) override;
    void OnTextInput(const TextInputEvent& event, KeyboardContext& context, std::vector<Action>& actions) override;

private:
    // The box's rectangle in the node.
    [[nodiscard]] Rect BoxBounds() const noexcept;
    // Within the range and rounded to its places.
    [[nodiscard]] double Fit(double value) const;
    // The text field that shows and edits the text: a child of the node without a collider, so the node takes the
    // pointer and the keyboard and hands the field what it edits (as a drop-down's search).
    [[nodiscard]] TextFieldComponent& Field();
    [[nodiscard]] const TextFieldComponent* FindField() const;
    // A caption or unit label, made on first use.
    [[nodiscard]] Visual2DNode& Label(std::optional<NodeId>& id, const char* name);
    // The frame behind the field, made on first use.
    [[nodiscard]] Visual2DNode& Frame();
    // The field's style without a frame of its own.
    [[nodiscard]] TextFieldStyle FieldStyle() const;
    void PaintFrame();
    void Layout();
    void ShowValue();
    // Takes the field's text as the value (Enter, a lost focus); true when the value changed.
    bool TakeText(std::vector<Action>& actions, std::int64_t timestampTicks);
    // Moves the value ticks steps from the shown number (typed or not) and reports ValueCommitted when it changed.
    void Step(int ticks, std::vector<Action>& actions, std::int64_t timestampTicks);
    // Puts the press's value back; true when a drag was going on.
    bool CancelDrag() noexcept;

    NumberBoxRange range_;
    NumberBoxStyle style_;
    std::wstring caption_;
    double value_{};
    std::optional<NodeId> frame_, field_, captionNode_, unitNode_;
    std::optional<ControlState> paintedFrame_;
    // A press on the box: where it began, the value and the text then (a cancel puts both back, so a number being
    // typed stays typed), and the number the drag moves from (the typed one). A drag once it moved the threshold.
    struct Press
    {
        float x{};
        double value{};
        std::wstring text;
        double from{};
    };
    std::optional<Press> press_;
    bool dragging_{};
    bool focused_{};
    // Give the keyboard up in the next turn (after a drag, ReleaseFocus).
    bool releasePending_{};
    // Wheel turns short of a whole notch, kept for the next turn.
    float wheelRemainder_{};
    // What was laid out, so a resize or another style lays out again.
    Size laidOut_{};
    bool layoutPending_{true};
};

[[nodiscard]] Visual2DNode& CreateNumberBox(Visual2DNode& parent, Rect bounds, NumberBoxRange range, double value,
                                            NumberBoxStyle style = {}, std::string name = "NumberBox");

} // namespace PhantomCore

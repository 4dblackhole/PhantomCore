#pragma once

// A single-line text field drawn by the engine: the Windows IME composes into it, and it takes the keyboard focus
// from Visual2DKeyboardRouter.

#include "Text/TextEditBuffer.h"
#include "Visual2D/Controls/ControlStyle.h"
#include "Visual2D/Visual2DComponents.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>


namespace PhantomCore
{
// The default frame: the Sprite's default colours, a darker blue while focused.
[[nodiscard]] inline StateColors FocusedFrame() noexcept
{
    StateColors frame;
    frame.focused = Color{0.24F, 0.28F, 0.36F, 1.0F};
    return frame;
}

// How a text field looks. The engine gives defaults only; a game fills it from its skin.
struct TextFieldStyle
{
    // The shown text (composition included) and the placeholder each take the face text.fonts picks for them.
    ControlTextStyle text{};
    Color placeholderColor{1.0F, 1.0F, 1.0F, 0.45F};
    Color caretColor{1.0F, 1.0F, 1.0F, 1.0F};
    float caretWidth{2.0F};
    Color selectionColor{0.26F, 0.47F, 0.86F, 0.55F};
    Color compositionUnderlineColor{1.0F, 1.0F, 1.0F, 0.9F};
    // The whole composition gets the thin line, the part being converted the thick one.
    float compositionUnderlineThickness{1.0F};
    float targetUnderlineThickness{2.0F};
    // The frame in each state; the focused colour and image (normal when empty) while the field has the keyboard.
    StateColors frame{FocusedFrame()};
    float cornerRadius{6.0F};
    // Room between the frame and the text on the left and the right.
    float horizontalPadding{10.0F};
};

// A number field whose number a horizontal drag changes: from the number at the press, unitsPerPixel per Canvas unit
// moved, kept within [minimum, maximum]. A press that does not move threshold units stays a click (the caret, then
// typing). The drag reports ValueChanged as the number changes and ValueCommitted at the release, then gives up the
// focus; a drag that ends without a release (hidden, disabled, the focus lost) puts the number back at once and
// reports nothing. The actions carry the number as a double, exact for every int32 and up to 2^53.
struct NumberScrub
{
    double unitsPerPixel{1.0};
    std::int64_t minimum{};
    std::int64_t maximum{};
    float threshold{4.0F};
};

// Edits the text of its node. CreateTextField assembles the node: a Sprite frame, a rectangle collider and this
// component, which keeps its parts (text, placeholder, selection, underlines, caret) in one clipped child.
// Reports TextChanged, TextSubmitted (Enter) and TextCanceled (Escape, which also gives up the focus) actions.
// Clicks place the caret, a drag selects, a double click selects a word. Ctrl+A/C/X/V, Shift+Delete,
// Ctrl+Insert, Shift+Insert, arrows, Home and End edit as in a Windows edit box; Tab does nothing.
class TextFieldComponent final : public Visual2DComponent
{
public:
    // maxLength above MaximumDrawnTextUnits is lowered to it.
    explicit TextFieldComponent(TextFieldStyle style = {}, TextFieldRules rules = {});

    // The committed text (without a composition).
    [[nodiscard]] std::wstring_view Text() const noexcept;
    // The text as shown: the committed text with a composition in place.
    [[nodiscard]] std::wstring_view ShownText() const noexcept;
    // Replaces the text without an action; drops a composition and puts the caret at the end.
    void SetText(std::wstring_view text);
    [[nodiscard]] std::wstring_view Placeholder() const noexcept;
    // Shown while the field is empty and not focused.
    void SetPlaceholder(std::wstring placeholder);
    [[nodiscard]] const TextFieldStyle& Style() const noexcept;
    void SetStyle(TextFieldStyle style);
    [[nodiscard]] const TextFieldRules& Rules() const noexcept;
    void SetRules(TextFieldRules rules);
    void SelectAll();
    // Empty (the default): a drag selects text. Given: the drag changes the number (NumberScrub).
    void SetScrub(std::optional<NumberScrub> scrub) noexcept;
    [[nodiscard]] bool IsScrubbing() const noexcept;
    // Whether Enter also gives up the focus after its TextSubmitted, as a form's number box does; off by default.
    void SetSubmitReleasesFocus(bool releases) noexcept;
    // Gives the focus up in the next keyboard turn, as after a drag: for a screen that starts another keyboard edit
    // of its own. Nothing while the field has no focus.
    void ReleaseFocus() noexcept;

    [[nodiscard]] bool HasKeyboardFocus() const noexcept;
    [[nodiscard]] bool IsComposing() const noexcept;
    [[nodiscard]] std::size_t Caret() const noexcept;
    [[nodiscard]] std::size_t SelectionStart() const noexcept;
    [[nodiscard]] std::size_t SelectionEnd() const noexcept;
    // Whether the caret is drawn now: focused, the window in front, the blink on, and the renderer's caret
    // stops known for the shown text (they are not in the frame right after an edit).
    [[nodiscard]] bool IsCaretShown() const noexcept;

    void Update(double elapsedSeconds) override;
    void OnPointerPress(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerMove(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPressEnded() noexcept override;
    [[nodiscard]] bool AcceptsKeyboardFocus() const noexcept override;
    [[nodiscard]] bool ComposesText() const noexcept override;
    void OnKeyboardFocusGained(KeyboardContext& context, std::vector<Action>& actions) override;
    void OnKeyboardFocusLost(bool commitComposition, KeyboardContext& context, std::vector<Action>& actions) override;
    void OnKeyboardTurn(KeyboardContext& context, std::vector<Action>& actions) override;
    void OnTextInput(const TextInputEvent& event, KeyboardContext& context, std::vector<Action>& actions) override;

private:
    // The child nodes that draw the field, found again by id (a game may remove them; they are then rebuilt).
    struct Parts
    {
        Visual2DNode& content;
        Visual2DNode& selection;
        TextVisualComponent& text;
        TextVisualComponent& placeholder;
        Visual2DNode& compositionLine;
        Visual2DNode& targetLine;
        Visual2DNode& caret;
    };
    struct PartIds
    {
        NodeId content{};
        NodeId selection{};
        NodeId text{};
        NodeId placeholder{};
        NodeId compositionLine{};
        NodeId targetLine{};
        NodeId caret{};
    };
    struct PressRecord
    {
        double time{};
        Point position{};
    };

    [[nodiscard]] TextFont FontFor(std::wstring_view text) const;
    [[nodiscard]] Parts EnsureParts();
    [[nodiscard]] std::optional<Parts> FindParts();
    void ApplyStyle(Parts& parts);
    // Turns an edit into actions and the clipboard write, restarts the blink and shows the new text.
    void Finish(TextEditResult result, ITextInputHost* host, std::vector<Action>& actions);
    void ShowText();
    // Places the caret, selection and underlines from the renderer's stops; hides them while the stops do not
    // match the shown text.
    void Layout();
    [[nodiscard]] std::span<const CaretStop> ShownStops();
    // The stops when they match the shown text; an empty text has the single stop 0.
    [[nodiscard]] std::optional<std::span<const CaretStop>> MatchingStops();
    [[nodiscard]] float StopX(std::span<const CaretStop> stops, std::size_t index) const noexcept;
    [[nodiscard]] float CaretHeight(const Visual2DNode& content) const noexcept;
    [[nodiscard]] std::optional<std::size_t> IndexAt(Point localPosition);
    // A second press close enough in time and place to the first (the user's double-click settings).
    [[nodiscard]] bool IsDoubleClick(const PressRecord& first, Point position) const noexcept;
    [[nodiscard]] bool BlinkOn() const noexcept;
    void RestartBlink() noexcept;
    // The caret in window pixels for the IME; empty while it is not placed.
    [[nodiscard]] std::optional<TextInputArea> CaretArea(const KeyboardContext& context);
    void HandleEditKey(const TextInputEvent::EditKey& key, KeyboardContext& context, std::vector<Action>& actions);
    // Commits this field's own copy of the composition and cancels the IME's, telling the router (whose late-result
    // guard keeps the text from going in twice). Nothing without a composition.
    [[nodiscard]] TextEditResult CommitOwnComposition(KeyboardContext& context);
    // Moves a caret or anchor that stands inside a cluster (placed by code point before the stops were known) to
    // the cluster's start.
    void SnapToStops(std::span<const CaretStop> stops);
    bool Scrub(const PointerEvent& event, std::vector<Action>& actions);
    // Ends a drag without its commit and puts the number at the press back.
    void CancelScrub() noexcept;

    TextEditBuffer buffer_;
    TextFieldStyle style_;
    std::wstring placeholder_;
    // The committed text with the composition, as last given to the text part.
    std::wstring shown_;
    std::optional<PartIds> parts_;
    // How far the text is moved left so the caret stays in view.
    float scroll_{};
    // Seconds of Update; the blink and double clicks are timed by it.
    double clock_{};
    double blinkStart_{};
    std::optional<double> blinkSeconds_{DefaultCaretBlinkSeconds};
    DoubleClickSettings doubleClick_{};
    // Client pixels per logical unit of the focused Canvas, for the double-click distance.
    float pixelScale_{1.0F};
    std::optional<PressRecord> lastPress_;
    // The caret area last given to the IME.
    std::optional<TextInputArea> imeArea_;
    bool focused_{};
    bool windowActive_{true};
    // A click committed the composition; the IME's own copy is cancelled in the next keyboard turn.
    bool imeCancelPending_{};
    bool caretShown_{};
    std::optional<NumberScrub> scrub_;
    // Where a press on a number field started and the number then; empty when the text was no number.
    struct ScrubStart
    {
        float x{};
        std::int64_t value{};
    };
    std::optional<ScrubStart> scrubStart_;
    bool scrubbing_{};
    // A finished drag or ReleaseFocus gives the focus up in the next keyboard turn.
    bool releasePending_{};
    bool submitReleasesFocus_{};
};

} // namespace PhantomCore

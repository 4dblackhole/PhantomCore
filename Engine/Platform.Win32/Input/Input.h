#pragma once

// Input feature: timestamped Win32 Raw Input state and events.

#include "System/Borrowed.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>


namespace PhantomCore
{
enum class MouseButton : std::uint8_t
{
    Left,
    Right,
    Middle,
    X1,
    X2,
    Count,
};

// Names the kinds of InputEvent, in the order of InputEvent::Kind.
enum class InputEventType : std::uint8_t
{
    KeyPressed,
    KeyReleased,
    MouseButtonPressed,
    MouseButtonReleased,
    MouseMoved,
    MouseWheel,
};

// One timestamped Raw Input edge or movement, with the data only that kind carries.
struct InputEvent
{
    // Keys are Win32 Virtual-Key values.
    struct KeyPress
    {
        std::uint16_t virtualKey{};
    };
    struct KeyRelease
    {
        std::uint16_t virtualKey{};
    };
    struct MouseButtonPress
    {
        MouseButton button{};
    };
    struct MouseButtonRelease
    {
        MouseButton button{};
    };
    struct MouseMove
    {
        std::int32_t deltaX{};
        std::int32_t deltaY{};
    };
    struct MouseWheel
    {
        float delta{};
    };
    using Kind = std::variant<KeyPress, KeyRelease, MouseButtonPress, MouseButtonRelease, MouseMove, MouseWheel>;

    Kind kind;
    std::int64_t performanceCounterTicks{};

    [[nodiscard]] InputEventType Type() const noexcept
    {
        return static_cast<InputEventType>(kind.index());
    }
    // The Virtual-Key of a key press or release; empty for a mouse event.
    [[nodiscard]] std::optional<std::uint16_t> Key() const noexcept
    {
        if (const auto* press = std::get_if<KeyPress>(&kind))
            return press->virtualKey;
        if (const auto* release = std::get_if<KeyRelease>(&kind))
            return release->virtualKey;
        return std::nullopt;
    }
    // The button of a mouse button press or release; empty for another kind.
    [[nodiscard]] std::optional<MouseButton> Button() const noexcept
    {
        if (const auto* press = std::get_if<MouseButtonPress>(&kind))
            return press->button;
        if (const auto* release = std::get_if<MouseButtonRelease>(&kind))
            return release->button;
        return std::nullopt;
    }
};
static_assert(std::variant_size_v<InputEvent::Kind> == static_cast<std::size_t>(InputEventType::MouseWheel) + 1);

// Names the kinds of TextInputEvent, in the order of TextInputEvent::Kind.
enum class TextInputEventType : std::uint8_t
{
    EditKey,
    Character,
    CompositionUpdate,
    CompositionCommit,
    CompositionEnd,
    WindowDeactivated,
    WindowActivated,
};

// One text-editing message of the window, kept apart from the Raw Input stream: it has no QPC time and is never
// a timing source. Recorded only while a text input host is active (see ITextInputHost).
struct TextInputEvent
{
    // A key-down of the window (repeats included) that the IME did not take. The modifiers are the key state
    // when the message arrived; alt marks Alt held (AltGr is Ctrl+Alt: control is then false).
    struct EditKey
    {
        std::uint16_t virtualKey{};
        bool control{};
        bool shift{};
        bool alt{};
    };
    // A typed character, a surrogate pair already joined; control characters never come here.
    struct Character
    {
        char32_t codePoint{};
    };
    // The IME's composition string now. cursor is a UTF-16 index into text; the target is the part being
    // converted (empty when targetBegin == targetEnd). Empty text means no composition is shown.
    struct CompositionUpdate
    {
        std::wstring text;
        std::size_t cursor{};
        std::size_t targetBegin{};
        std::size_t targetEnd{};
    };
    // Text the IME finished composing.
    struct CompositionCommit
    {
        std::wstring text;
    };
    struct CompositionEnd
    {
    };
    // Another program's window came to the front, and then this one again.
    struct WindowDeactivated
    {
    };
    struct WindowActivated
    {
    };
    using Kind = std::variant<EditKey, Character, CompositionUpdate, CompositionCommit, CompositionEnd,
                              WindowDeactivated, WindowActivated>;

    Kind kind;

    [[nodiscard]] TextInputEventType Type() const noexcept
    {
        return static_cast<TextInputEventType>(kind.index());
    }
};
static_assert(std::variant_size_v<TextInputEvent::Kind> ==
              static_cast<std::size_t>(TextInputEventType::WindowActivated) + 1);

// Public snapshot and timestamped event stream populated by Win32 Raw Input.
// PumpMessages begins a fresh update turn before dispatching messages:
// pressed/released, mouse deltas, wheel, and Events() are therefore only
// for that turn, while IsKeyDown/IsMouseButtonDown persist as held state.
class InputState final
{
public:
    InputState();
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    // Accepts a Win32 Virtual-Key value (for example VK_ESCAPE or 'W').
    // Raw Input keeps left/right modifier keys distinct, so query
    // VK_LSHIFT/VK_RSHIFT, VK_LCONTROL/VK_RCONTROL, or VK_LMENU/VK_RMENU.
    [[nodiscard]] bool IsKeyDown(std::uint16_t virtualKey) const noexcept;
    [[nodiscard]] bool WasKeyPressed(
        std::uint16_t virtualKey) const noexcept;
    [[nodiscard]] bool WasKeyReleased(
        std::uint16_t virtualKey) const noexcept;

    [[nodiscard]] bool IsMouseButtonDown(MouseButton button) const noexcept;
    [[nodiscard]] bool WasMouseButtonPressed(MouseButton button) const noexcept;
    [[nodiscard]] bool WasMouseButtonReleased(MouseButton button) const noexcept;

    [[nodiscard]] std::int32_t MouseDeltaX() const noexcept;
    [[nodiscard]] std::int32_t MouseDeltaY() const noexcept;
    // Absolute Win32 client coordinates are a pointer-placement snapshot.
    // Raw Input events remain the authoritative timestamped input stream.
    [[nodiscard]] std::int32_t MousePositionX() const noexcept;
    [[nodiscard]] std::int32_t MousePositionY() const noexcept;
    [[nodiscard]] bool IsMouseInsideWindow() const noexcept;
    [[nodiscard]] float MouseWheelDelta() const noexcept;
    [[nodiscard]] std::span<const InputEvent> Events() const noexcept;
    // This Update's text-editing messages in arrival order; always empty while no text input host is active.
    [[nodiscard]] std::span<const TextInputEvent> TextEvents() const noexcept;
    [[nodiscard]] std::int64_t PerformanceCounterFrequency() const noexcept;
    // This Update without its key presses and releases, key events, text events and wheel turns; held keys and
    // the pointer stay. What a Scene's own handlers see while open overlay content holds the keyboard
    // (Visual2DOverlayLayer::KeyboardScope): the input routers give those to the content, the screen behind keeps
    // updating without them.
    [[nodiscard]] InputState WithoutKeysOrWheel() const;
    // This Update without the pointer: no mouse button state, press, release, movement or wheel, and the pointer
    // outside the window; keys and text stay. What the Scenes see while a game-wide overlay above them holds the
    // pointer (SceneGameClient::ClaimsPointer), so a click on the overlay never also reaches the screen behind it.
    [[nodiscard]] InputState WithoutPointer() const;

private:
    friend class Win32Window;
    friend class Win32TextInputHost;
    friend struct InputStateTestAccess;

    static constexpr std::size_t KeyCount = 256;
    static constexpr std::size_t MouseButtonCount =
        static_cast<std::size_t>(MouseButton::Count);

    void BeginUpdate() noexcept;
    void Reset() noexcept;
    void SetPerformanceCounterFrequency(std::int64_t frequency) noexcept;
    void SetKey(
        std::uint16_t virtualKey,
        bool isDown,
        std::int64_t timestamp) noexcept;
    void SetMouseButton(
        MouseButton button,
        bool isDown,
        std::int64_t timestamp) noexcept;
    void AddMouseDelta(
        std::int32_t x,
        std::int32_t y,
        std::int64_t timestamp) noexcept;
    void SetMousePosition(
        std::int32_t x,
        std::int32_t y,
        bool insideWindow) noexcept;
    void AddMouseWheel(float delta, std::int64_t timestamp) noexcept;
    void PushEvent(const InputEvent& event) noexcept;
    // Starts or stops keeping text events from the next one on.
    void SetTextRecording(bool recording) noexcept;
    void PushTextEvent(TextInputEvent event) noexcept;

    std::array<bool, KeyCount> keysDown_{};
    std::array<bool, KeyCount> keysPressed_{};
    std::array<bool, KeyCount> keysReleased_{};
    std::array<bool, MouseButtonCount> mouseButtonsDown_{};
    std::array<bool, MouseButtonCount> mouseButtonsPressed_{};
    std::array<bool, MouseButtonCount> mouseButtonsReleased_{};
    std::int32_t mouseDeltaX_{};
    std::int32_t mouseDeltaY_{};
    std::int32_t mousePositionX_{};
    std::int32_t mousePositionY_{};
    bool mouseInsideWindow_{};
    float mouseWheelDelta_{};
    std::vector<InputEvent> events_;
    // Reserved when recording starts, so a focused text field reuses its capacity.
    std::vector<TextInputEvent> textEvents_;
    bool textRecording_{};
    bool eventStorageFailed_{};
    std::int64_t performanceCounterFrequency_{};
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

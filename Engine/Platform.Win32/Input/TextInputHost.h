#pragma once

// The window's text-input services for an engine text field: IME attachment, candidate placement, clipboard and
// the user's caret and double-click settings.

#include "System/Borrowed.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>


namespace PhantomCore
{
// A rectangle of the window's client area in pixels, top-left origin.
struct TextInputArea
{
    std::int32_t x{};
    std::int32_t y{};
    std::uint32_t width{};
    std::uint32_t height{};

    [[nodiscard]] friend bool operator==(const TextInputArea&, const TextInputArea&) noexcept = default;
};

// Half of one caret blink period where the system gives none (no host, or the setting cannot be read).
inline constexpr double DefaultCaretBlinkSeconds = 0.53;

// How far apart in time and client pixels two presses may be to count as a double click.
struct DoubleClickSettings
{
    double seconds{0.5};
    std::uint32_t width{4};
    std::uint32_t height{4};
};

// Borrowed from Run through EngineServices::textInput (null without a window). Calls belong to the game-loop
// thread. While no text field is active the IME is detached from the window, so a Korean or Japanese input
// mode never composes over the game, and InputState::TextEvents stays empty.
class ITextInputHost
{
public:
    virtual ~ITextInputHost() = default;

    // Attaches the IME and starts recording text events from the next message on.
    virtual void Activate() noexcept = 0;
    // Starts recording keys and characters with the IME detached (a list's type-ahead: no composition to show).
    // A host without such a mode records with the IME on.
    virtual void ActivateKeys() noexcept
    {
        Activate();
    }
    // Cancels any IME composition, detaches the IME and stops recording. The field keeps or drops its own copy
    // of the composition; the host never commits it.
    virtual void Deactivate() noexcept = 0;
    // Cancels the IME's composition without detaching it, after the field committed its own copy.
    virtual void CancelComposition() noexcept = 0;
    // Where the caret is, so the IME puts its candidate list beside it.
    virtual void SetCompositionArea(TextInputArea caret) noexcept = 0;
    // The clipboard's Unicode text; empty when there is none or another program holds the clipboard.
    [[nodiscard]] virtual std::optional<std::wstring> ReadClipboardText() = 0;
    // False when the clipboard cannot be written now.
    virtual bool WriteClipboardText(std::wstring_view text) noexcept = 0;
    // Half of one blink period; empty when the user turned blinking off.
    [[nodiscard]] virtual std::optional<double> CaretBlinkSeconds() const noexcept = 0;
    [[nodiscard]] virtual DoubleClickSettings DoubleClick() const noexcept = 0;
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

private:
    // In the interface, so every implementation lends itself; checked after the implementation's members are gone.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

#pragma once

#include "Input/Input.h"
#include "Input/TextInputHost.h"
#include "Input/Win32TextMessages.h"

#include <Windows.h>
#include <imm.h>

#include <optional>
#include <vector>


namespace PhantomCore
{
// The Win32 text input host of the game window. Win32Window owns it as a value member and forwards its window
// messages; Run lends it to the Client through EngineServices::textInput.
class Win32TextInputHost final : public ITextInputHost
{
public:
    Win32TextInputHost() = default;
    Win32TextInputHost(const Win32TextInputHost&) = delete;
    Win32TextInputHost& operator=(const Win32TextInputHost&) = delete;

    // Detaches the IME until a field activates the host. window and input are the owner's, which outlive it.
    void Initialize(HWND window, InputState& input) noexcept;
    // The window procedure's result for a text message the host handles in full; empty to go on as before
    // (a key or character message is recorded and still goes on).
    [[nodiscard]] std::optional<LRESULT> HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);
    // WM_ACTIVATEAPP. While active, records the change and cancels the IME's composition, which the field
    // commits from its own copy.
    void OnActivateApp(bool active) noexcept;
    // WM_DESTROY: the window is going away.
    void Detach() noexcept;

    void Activate() noexcept override;
    void ActivateKeys() noexcept override;
    void Deactivate() noexcept override;
    void CancelComposition() noexcept override;
    void SetCompositionArea(TextInputArea caret) noexcept override;
    [[nodiscard]] std::optional<std::wstring> ReadClipboardText() override;
    bool WriteClipboardText(std::wstring_view text) noexcept override;
    [[nodiscard]] std::optional<double> CaretBlinkSeconds() const noexcept override;
    [[nodiscard]] DoubleClickSettings DoubleClick() const noexcept override;

private:
    // Keeps the messages the IME sends back while the host itself calls it (a cancel, a move) out of the text
    // events: the router may be reading this Update's events at that moment.
    class Quiet final
    {
    public:
        explicit Quiet(Win32TextInputHost& host) noexcept;
        ~Quiet();
        Quiet(const Quiet&) = delete;
        Quiet& operator=(const Quiet&) = delete;

    private:
        Win32TextInputHost& host_; // style-allow(reference-member): a guard inside one call of the host
        bool previous_{};
    };

    [[nodiscard]] bool Recording() const noexcept;
    void Record(UINT message, WPARAM wParam, LPARAM lParam);
    void CancelImeComposition() noexcept;

    // The owner's window; cleared when it is destroyed.
    HWND window_{};
    // The window's own input context while it is detached; the system owns it with the window.
    HIMC defaultContext_{};
    // The owner's InputState, which Run declares before the window, so it outlives the host.
    Borrowed<InputState> input_;
    Win32TextMessageTranslator translator_;
    // Scratch for one message's events, reused.
    std::vector<TextInputEvent> translated_;
    bool active_{};
    // Active with the IME attached (a text field), not keys only (a list).
    bool composing_{};
    bool quiet_{};
};

} // namespace PhantomCore

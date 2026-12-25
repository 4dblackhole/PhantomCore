#pragma once

#include "Input/Input.h"
#include "Input/Win32TextInputHost.h"
#include "Window/WindowControl.h"

#include <Windows.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>


namespace PhantomCore
{
struct WindowConfig
{
    std::wstring title{L"My Rhythm Game"};
    std::uint32_t clientWidth{1280};
    std::uint32_t clientHeight{720};
    bool visible{true};
    WindowMode mode{WindowMode::Windowed};
    std::optional<WindowPosition> position{};
};

struct WindowSize
{
    std::uint32_t width{};
    std::uint32_t height{};
};

// Hears from the window what cannot wait for the next Update.
class IWindowSessionListener
{
public:
    // Windows is ending the session. The window answers the message only after this returns.
    virtual void OnSessionEnding() noexcept = 0;

protected:
    ~IWindowSessionListener() = default;
};

// Owns the native game window and translates messages into engine state.
class Win32Window final : public IWindowControl
{
public:
    Win32Window() = default;
    ~Win32Window();

    Win32Window(const Win32Window&) = delete;
    Win32Window& operator=(const Win32Window&) = delete;

    void Initialize(const WindowConfig& config, InputState& input);
    [[nodiscard]] bool PumpMessages();
    void SetTitle(const std::wstring& title) const noexcept;
    // Who hears that the session is ending, until it is set to nobody (nullptr). The listener outlives its time here.
    void ListenForSessionEnd(IWindowSessionListener* listener) noexcept;

    [[nodiscard]] WindowResolution ClientSize() const noexcept override;
    [[nodiscard]] std::variant<std::vector<WindowResolution>, std::string> DisplayResolutions() const override;
    [[nodiscard]] std::optional<std::string> SetClientSize(WindowResolution size) override;
    [[nodiscard]] WindowMode Mode() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetMode(WindowMode mode) override;
    [[nodiscard]] std::optional<WindowResolution> MonitorSize() const noexcept override;
    [[nodiscard]] WindowPosition Position() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetPosition(std::optional<WindowPosition> position) override;
    [[nodiscard]] std::optional<WindowPosition> TakeUserMove() noexcept override;
    void RequestPointerShape(PointerShape shape) noexcept override;
    // Run calls this after each Client Update: shows that Update's request (Arrow without one) and starts the next
    // Update at Arrow.
    void ShowRequestedPointer() noexcept;

    // The text input host of this window, lent to the Client through EngineServices::textInput.
    [[nodiscard]] ITextInputHost& TextInputHost() noexcept;
    [[nodiscard]] HWND Handle() const noexcept;
    [[nodiscard]] std::uint32_t ClientWidth() const noexcept;
    [[nodiscard]] std::uint32_t ClientHeight() const noexcept;
    [[nodiscard]] bool IsMinimized() const noexcept;
    // Shown, and another program's window is in front. A window of this
    // process in front (a dialog) keeps the game in the foreground.
    [[nodiscard]] bool IsInBackground() const noexcept;
    [[nodiscard]] double RefreshRateHz() const noexcept;

    // Each returns the value once after it changes, then empty until the next change.
    [[nodiscard]] std::optional<WindowSize> ConsumeResize() noexcept;
    [[nodiscard]] std::optional<double> ConsumeRefreshRateChange() noexcept;

private:
    static LRESULT CALLBACK StaticWindowProcedure(
        HWND window,
        UINT message,
        WPARAM wParam,
        LPARAM lParam);

    LRESULT WindowProcedure(UINT message, WPARAM wParam, LPARAM lParam);
    // A handler returns the message's result, or nothing to leave the message to default processing.
    using HandleMessage = std::optional<LRESULT> (Win32Window::*)(WPARAM wParam, LPARAM lParam);
    struct MessageHandler
    {
        UINT message{};
        HandleMessage handle{};
    };
    std::optional<LRESULT> OnInput(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnActivateApp(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnSize(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnDisplayChange(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnGetDpiScaledSize(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnDpiChanged(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnWindowPosChanged(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnExitSizeMove(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnSysCommand(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnSetCursor(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnEndSession(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnClose(WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnDestroy(WPARAM wParam, LPARAM lParam);
    void RegisterRawInputDevices();
    void ProcessRawInput(HRAWINPUT rawInputHandle);
    void ProcessRawKeyboard(
        const RAWKEYBOARD& keyboard,
        std::int64_t timestamp);
    void ProcessRawMouse(
        const RAWMOUSE& mouse,
        std::int64_t timestamp);
    void UpdateMouseCapture();
    void UpdateMousePosition() noexcept;
    // True when the pointer is over this window's client area, not over another window in front of it.
    [[nodiscard]] bool PointerOverClient() const noexcept;
    [[nodiscard]] HCURSOR PointerCursor() const noexcept;
    void ReleaseMouseCapture();
    void RefreshDisplayRate() noexcept;
    // Why the window could not be placed (it keeps its style and mode), or nothing.
    [[nodiscard]] std::optional<std::string> Place(WindowResolution size, WindowMode mode);
    // The window rectangle (origin at the client's top left) of the current client size with the frame of a scale.
    // Empty if Windows cannot measure the frame.
    [[nodiscard]] std::optional<RECT> FramedClient(UINT dpi) const noexcept;
    void UpdateBackdrop() noexcept;
    void UpdateCompositionPin(bool coversMonitor) noexcept;

    HINSTANCE instance_{};
    // Keeps this object in GWLP_USERDATA for the window procedure. The destructor destroys the window, so the
    // procedure never sees a destroyed object.
    HWND window_{};
    // Black window behind a Borderless picture that is smaller than its monitor.
    HWND backdrop_{};
    // One-pixel child that keeps a monitor-sized window composed (no tearing).
    HWND compositionPin_{};
    WindowMode mode_{WindowMode::Windowed};
    // Client-area position the Client or a finished drag asked for; empty
    // uses the default placement of the mode.
    std::optional<WindowPosition> placement_{};
    // Where a finished drag left the window, until the Client takes it. Read when the drag ends: by the time it is
    // taken the window may be minimized or in another drag, where its position says nothing.
    std::optional<WindowPosition> userMove_{};
    // Not owned; Run sets it for the time its main loop runs.
    IWindowSessionListener* sessionListener_{};
    // Run's InputState. Run declares it before the window, so it is destroyed after the window.
    Borrowed<InputState> input_;
    Win32TextInputHost textInput_;
    std::uint32_t clientWidth_{};
    std::uint32_t clientHeight_{};
    // Last non-empty client size Run has not taken yet.
    std::optional<WindowSize> pendingResize_{};
    bool minimized_{};
    bool visible_{};
    bool processInFront_{};
    bool mouseCaptured_{};
    // Shared system cursors (LoadCursorW with no module), which are never destroyed. Indexed by PointerShape.
    std::array<HCURSOR, 2> pointerCursors_{};
    // The shape asked for during the current Update, and the one shown.
    PointerShape requestedPointer_{PointerShape::Arrow};
    PointerShape pointer_{PointerShape::Arrow};
    double refreshRateHz_{60.0};
    // Changed rate Run has not taken yet.
    std::optional<double> pendingRefreshRateHz_{};
    // Monitor and whole-number rate the exact rate was last read for.
    HMONITOR rateMonitor_{};
    DWORD nominalRateHz_{};
};

} // namespace PhantomCore

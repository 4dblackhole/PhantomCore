#include "WindowControlTests.h"
#include "PhantomCore.h"
#include <iostream>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include <Windows.h>
#include <algorithm>
#include <stdexcept>
#include <thread>

using namespace PhantomCore;

namespace
{
    void Check(bool value, const char *message)
    {
        if (!value)
            throw std::runtime_error(message);
    }
    // This process's top-level window of the class; another program running the engine has one of the same class.
    [[nodiscard]] HWND FindOwnWindow(const wchar_t *className)
    {
        for (HWND window = FindWindowExW(nullptr, nullptr, className, nullptr); window != nullptr;
             window = FindWindowExW(nullptr, window, className, nullptr))
        {
            DWORD process{};
            GetWindowThreadProcessId(window, &process);
            if (process == GetCurrentProcessId())
                return window;
        }
        return nullptr;
    }
    struct ResizeReport
    {
        bool resized{}, rendered{}, shutdown{};
    };
    class ResizeClient final : public IGameClient
    {
      public:
        explicit ResizeClient(ResizeReport &report) : report_(report)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            window_ = services.windowControl;
            size_ = services.window.Get();
            if (window_ == nullptr)
                throw std::runtime_error("Run provides window control.");
            const auto initial = window_->ClientSize();
            const auto empty = window_->SetClientSize({0, 720});
            Check(empty && !empty->empty() && window_->ClientSize() == initial,
                  "Invalid resize preserves dimensions.");
            Check(window_->SetClientSize({16385, 720}).has_value(), "Reject dimensions exceeding the graphics limit.");
            const auto listed = window_->DisplayResolutions();
            Check(std::holds_alternative<std::vector<WindowResolution>>(listed), "Describe the window's monitor.");
            const auto &modes = std::get<std::vector<WindowResolution>>(listed);
            Check(!modes.empty(), "Enumerate native display modes.");
            for (std::size_t i = 0; i < modes.size(); ++i)
                for (std::size_t j = i + 1; j < modes.size(); ++j)
                    Check(modes[i] != modes[j], "Deduplicate refresh rates.");
            Check(!window_->SetClientSize({960, 540}), "Native resize accepted.");
            TestCollapsedClientArea();
            TestWindowModes();
            TestWindowPosition();
            TestPhysicalPixels();
            Check(!report_.resized, "OnResize is deferred outside initialization.");
        }
        bool Update(const UpdateContext &context) override
        {
            Check(context.totalSeconds < 10, "Resize completes promptly.");
            return !report_.rendered;
        }
        void Render(const RenderContext &context) override
        {
            Check(report_.resized && window_->ClientSize() == WindowResolution{960, 540},
                  "Renderer receives native size before rendering.");
            Check(context.width == 960 && context.height == 540, "Swap chain matches client size.");
            // The services' size is the native client area, not only the window control's own record of it.
            Check(size_->ClientSize() == NativeClientSize() && size_->ClientSize() == WindowResolution{960, 540},
                  "The services' window size follows the resize.");
            report_.rendered = true;
        }
        void OnResize(std::uint32_t width, std::uint32_t height) override
        {
            report_.resized = width == 960 && height == 540;
        }
        void Shutdown() noexcept override
        {
            report_.shutdown = true;
            window_ = nullptr;
        }

      private:
        [[nodiscard]] static HWND NativeWindow()
        {
            const HWND native = FindOwnWindow(L"PhantomCore.D3D12.Window");
            Check(native != nullptr, "The engine window exists.");
            return native;
        }
        [[nodiscard]] static WindowResolution NativeClientSize()
        {
            RECT client{};
            Check(GetClientRect(NativeWindow(), &client) != FALSE, "The client area is read.");
            return {static_cast<std::uint32_t>(client.right - client.left),
                    static_cast<std::uint32_t>(client.bottom - client.top)};
        }
        // Per-Monitor V2: the window's pixels are physical, so the monitor size is the monitor's own mode (no 150 %
        // stretch), and a monitor with another scale (WM_DPICHANGED) keeps the client size while the frame follows.
        // The client size checks need a window that is not filling the monitor: 960x540 from the tests before.
        void TestPhysicalPixels()
        {
            const HWND native = NativeWindow();
            Check(AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(native),
                                               DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != FALSE,
                  "The engine window is Per-Monitor V2 DPI aware.");
            MONITORINFOEXW monitor{};
            monitor.cbSize = sizeof(monitor);
            Check(GetMonitorInfoW(MonitorFromWindow(native, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE,
                  "The window's monitor is read.");
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            Check(EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode) != FALSE,
                  "The monitor's mode is read.");
            Check(window_->MonitorSize() == WindowResolution{mode.dmPelsWidth, mode.dmPelsHeight},
                  "The monitor size is the monitor's mode in pixels, whatever the display scale.");
            // A sent WM_DPICHANGED does not change the window's own scale, so Windows keeps drawing the old frame and
            // the client area grows by the difference. The check is the rectangle the window asks for: the client size
            // with the new scale's frame, at the suggested top left. A real scale change is checked by hand.
            const auto client = window_->ClientSize();
            const auto style = static_cast<DWORD>(GetWindowLongPtrW(native, GWL_STYLE));
            const auto extended = static_cast<DWORD>(GetWindowLongPtrW(native, GWL_EXSTYLE));
            const auto framed = [&](const UINT scale) {
                RECT outer{0, 0, static_cast<LONG>(client.width), static_cast<LONG>(client.height)};
                Check(AdjustWindowRectExForDpi(&outer, style, FALSE, extended, scale) != FALSE,
                      "The frame for a scale is read.");
                return outer;
            };
            const UINT dpi = GetDpiForWindow(native);
            const RECT expected = framed(dpi * 3 / 2);
            const RECT current = framed(dpi);
            Check(expected.right - expected.left > current.right - current.left, "The frame grows with the scale.");
            SIZE scaled{};
            Check(SendMessageW(native, WM_GETDPISCALEDSIZE, dpi * 3 / 2, reinterpret_cast<LPARAM>(&scaled)) != FALSE,
                  "The window gives its own size for a new scale.");
            Check(scaled.cx == expected.right - expected.left && scaled.cy == expected.bottom - expected.top,
                  "The size for a new scale is the client with that scale's frame.");
            RECT suggested{};
            Check(GetWindowRect(native, &suggested) != FALSE, "The window rectangle is read.");
            SendMessageW(native, WM_DPICHANGED, MAKEWPARAM(dpi * 3 / 2, dpi * 3 / 2), reinterpret_cast<LPARAM>(&suggested));
            RECT placed{};
            Check(GetWindowRect(native, &placed) != FALSE, "The window rectangle is read.");
            Check(placed.left == suggested.left && placed.top == suggested.top,
                  "A scale change places the window at the suggested top left.");
            Check(placed.right - placed.left == expected.right - expected.left,
                  "A scale change asks for the client width with the new scale's frame.");
            Check(placed.bottom - placed.top == expected.bottom - expected.top,
                  "A scale change asks for the client height with the new scale's frame.");
            Check(!window_->SetClientSize(client), "The window returns to its client size.");
            Check(NativeClientSize() == client, "The client area is back at its size.");
        }
        // A client area dragged down to nothing (the bottom edge up to the title bar) reports a zero side in WM_SIZE.
        // The window keeps its last size, so the services never report an empty one (a Canvas cannot take it).
        void TestCollapsedClientArea()
        {
            const HWND native = NativeWindow();
            Check(size_->ClientSize() == WindowResolution{960, 540} && NativeClientSize() == size_->ClientSize(),
                  "The services' window size is the native client area.");
            SendMessageW(native, WM_SIZE, SIZE_RESTORED, MAKELPARAM(960, 0));
            Check(size_->ClientSize() == WindowResolution{960, 540}, "A client area with no height keeps the last size.");
            SendMessageW(native, WM_SIZE, SIZE_RESTORED, MAKELPARAM(0, 540));
            Check(size_->ClientSize() == WindowResolution{960, 540}, "A client area with no width keeps the last size.");
            SendMessageW(native, WM_SIZE, SIZE_MINIMIZED, 0);
            Check(size_->ClientSize() == WindowResolution{960, 540}, "A minimized window keeps the last size.");
            SendMessageW(native, WM_SIZE, SIZE_RESTORED, MAKELPARAM(960, 540));
        }
        // Runs on the hidden 960x540 window and leaves it Windowed at that size.
        void TestWindowModes()
        {
            HWND native = FindOwnWindow(L"PhantomCore.D3D12.Window");
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            Check(GetMonitorInfoW(MonitorFromWindow(native, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE,
                  "Read the test monitor.");
            const RECT screen = monitor.rcMonitor;
            const LONG screenWidth = screen.right - screen.left;
            const LONG screenHeight = screen.bottom - screen.top;
            Check(screenWidth > 960 && screenHeight > 540, "The window mode test needs a monitor larger than 960x540.");
            const auto framed = [native] { return (GetWindowLongPtrW(native, GWL_STYLE) & WS_CAPTION) == WS_CAPTION; };
            const auto outer = [native]
            {
                RECT rectangle{};
                GetWindowRect(native, &rectangle);
                return rectangle;
            };
            Check(window_->Mode() == WindowMode::Windowed && framed(), "A window starts framed.");

            Check(!window_->SetMode(WindowMode::Borderless) && window_->Mode() == WindowMode::Borderless,
                  "Borderless mode accepted.");
            Check(!framed() && window_->ClientSize() == WindowResolution{960, 540},
                  "Borderless drops the frame and keeps the client size.");
            Check(outer().left - screen.left == (screenWidth - 960) / 2 &&
                      outer().top - screen.top == (screenHeight - 540) / 2,
                  "Borderless centres the picture on its monitor.");
            Check(FindOwnWindow(L"PhantomCore.D3D12.Backdrop") == nullptr,
                  "A hidden window shows no backdrop.");

            Check(!window_->SetMode(WindowMode::Windowed) && framed(), "Windowed mode restores the frame.");
            Check(window_->ClientSize() == WindowResolution{960, 540}, "Changing the mode keeps the client size.");
            const WindowResolution full{static_cast<std::uint32_t>(screenWidth),
                                        static_cast<std::uint32_t>(screenHeight)};
            Check(!window_->SetClientSize(full) && !framed(),
                  "A windowed size that covers the monitor has no frame.");
            Check(outer().left == screen.left && outer().top == screen.top && window_->ClientSize() == full,
                  "A monitor-sized picture fills the monitor.");
            // A window alone on its monitor would be shown without the compositor and could tear;
            // the one-pixel child in its corner keeps it composed.
            const auto pinShown = [native]
            {
                const HWND pin = FindWindowExW(native, nullptr, L"PhantomCore.D3D12.CompositionPin", nullptr);
                return pin != nullptr && (GetWindowLongPtrW(pin, GWL_STYLE) & WS_VISIBLE) != 0;
            };
            const HWND pin = FindWindowExW(native, nullptr, L"PhantomCore.D3D12.CompositionPin", nullptr);
            RECT pinRectangle{};
            Check(pinShown() && GetWindowRect(pin, &pinRectangle) != FALSE,
                  "A monitor-sized window shows its composition pin.");
            const bool onePixel = pinRectangle.right - pinRectangle.left == 1 && pinRectangle.bottom - pinRectangle.top == 1;
            Check(onePixel && pinRectangle.right == screen.right && pinRectangle.bottom == screen.bottom,
                  "The composition pin is the bottom-right pixel.");
            Check(!window_->SetClientSize({960, 540}) && framed(),
                  "A smaller windowed size gets its frame back.");
            Check(!pinShown(), "A window smaller than its monitor hides the composition pin.");
            const RECT restored = outer();
            const bool onScreen = restored.left >= monitor.rcWork.left && restored.top >= monitor.rcWork.top;
            Check(onScreen && window_->ClientSize() == WindowResolution{960, 540},
                  "The framed window returns inside the work area.");
        }
        // Runs on the hidden, framed 960x540 window and leaves it that way with no remembered position.
        void TestWindowPosition()
        {
            HWND native = FindOwnWindow(L"PhantomCore.D3D12.Window");
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            Check(GetMonitorInfoW(MonitorFromWindow(native, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE,
                  "Read the test monitor.");
            const RECT screen = monitor.rcMonitor;
            const RECT work = monitor.rcWork;
            const auto screenWidth = static_cast<std::int32_t>(screen.right - screen.left);
            const auto screenHeight = static_cast<std::int32_t>(screen.bottom - screen.top);
            const auto outer = [native]
            {
                RECT rectangle{};
                GetWindowRect(native, &rectangle);
                return rectangle;
            };
            Check(window_->MonitorSize() == WindowResolution{static_cast<std::uint32_t>(screenWidth),
                                                             static_cast<std::uint32_t>(screenHeight)},
                  "The monitor size is the size of the window's monitor.");

            Check(!window_->SetMode(WindowMode::Borderless), "Borderless mode accepted.");
            Check(!window_->SetPosition(WindowPosition{100, 50}) && window_->Position() == WindowPosition{100, 50},
                  "Borderless places the picture at the requested position.");
            Check(outer().left == screen.left + 100 && outer().top == screen.top + 50,
                  "The position is measured from the monitor's top-left corner.");
            Check(!window_->SetPosition(WindowPosition{-500, 100000}) &&
                      window_->Position() == WindowPosition{0, screenHeight - 540},
                  "A position outside the monitor is brought back inside it.");
            Check(!window_->SetPosition(std::nullopt) &&
                      window_->Position() == WindowPosition{(screenWidth - 960) / 2, (screenHeight - 540) / 2},
                  "Forgetting the position centres the picture again.");

            Check(!window_->SetPosition(WindowPosition{100, 50}) && !window_->SetMode(WindowMode::Windowed),
                  "Windowed mode accepted with a remembered position.");
            const RECT framedOuter = outer();
            const bool insideWork = framedOuter.left >= work.left && framedOuter.top >= work.top;
            Check(insideWork && framedOuter.right <= work.right && framedOuter.bottom <= work.bottom,
                  "A framed window with a remembered position stays inside the work area.");
            Check(!window_->SetPosition(WindowPosition{-10000, -10000}) && outer().left >= work.left &&
                      outer().top >= work.top,
                  "A framed window is not moved above or left of the work area.");

            Check(!window_->TakeUserMove(), "No user move is reported before one happens.");
            SetWindowPos(native, nullptr, work.left + 40, work.top + 30, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            SendMessageW(native, WM_EXITSIZEMOVE, 0, 0);
            const WindowPosition dropped = window_->Position();
            // The window is somewhere else by the time the Client asks (as when it was minimized in between).
            SetWindowPos(native, nullptr, work.left + 90, work.top + 70, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            const std::optional<WindowPosition> userMove = window_->TakeUserMove();
            Check(userMove == dropped, "A finished drag reports where it left the window.");
            const WindowPosition moved = userMove.value_or(WindowPosition{});
            Check(!window_->TakeUserMove(), "A user move is reported once.");
            Check(!window_->SetClientSize({800, 450}) && window_->Position() == moved,
                  "A size change keeps the position the user dragged to.");
            Check(!window_->SetClientSize({960, 540}) && !window_->SetPosition(std::nullopt),
                  "The window returns to 960x540 with no remembered position.");
        }
        ResizeReport &report_;
        IWindowControl *window_{};
        // The services' live size, lent by Run until Shutdown.
        const IWindowSize *size_{};
    };
    // Requests a pointer shape in some Updates and checks, in the next Update, the cursor the window sets when
    // Windows asks (WM_SETCURSOR) over the client area and over the frame.
    class PointerClient final : public IGameClient
    {
      public:
        explicit PointerClient(bool &finished) : finished_(finished)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            window_ = services.windowControl;
            Check(window_ != nullptr, "Run provides window control.");
            native_ = FindOwnWindow(L"PhantomCore.D3D12.Window");
            Check(native_ != nullptr, "The engine window exists.");
            arrow_ = LoadCursorW(nullptr, IDC_ARROW);
            vertical_ = LoadCursorW(nullptr, IDC_SIZENS);
            // Nothing asked yet: the client area shows the arrow.
            Check(CursorOver(HTCLIENT) == arrow_, "The pointer starts as the arrow.");
        }
        bool Update(const UpdateContext &context) override
        {
            Check(context.totalSeconds < 10, "The pointer checks finish promptly.");
            const std::uint64_t step = context.updateIndex;
            if (step < Steps)
            {
                CheckStep(step);
                return true;
            }
            // Many shape changes in a row: each one is shown after its own Update and none outlives it.
            if (const std::uint64_t stress = step - Steps; stress < StressUpdates)
            {
                const bool afterRequest = stress % 2 == 0;
                Check(CursorOver(HTCLIENT) == (afterRequest ? vertical_ : arrow_),
                      "Each Update shows only its own request.");
                if (!afterRequest)
                    window_->RequestPointerShape(PointerShape::ResizeVertical);
                return true;
            }
            finished_ = true;
            return false;
        }
        void Render(const RenderContext &) override
        {
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void Shutdown() noexcept override
        {
            window_ = nullptr;
        }

      private:
        static constexpr std::uint64_t Steps = 4;
        // Even: after a request (up-and-down arrow), with no new one; odd: after none (arrow), with a new one.
        static constexpr std::uint64_t StressUpdates = 1000;
        void CheckStep(const std::uint64_t step)
        {
            switch (step)
            {
            case 0:
                // The last request of an Update wins.
                window_->RequestPointerShape(PointerShape::ResizeVertical);
                window_->RequestPointerShape(PointerShape::Arrow);
                window_->RequestPointerShape(PointerShape::ResizeVertical);
                return;
            case 1:
                Check(CursorOver(HTCLIENT) == vertical_, "A request shows after its Update.");
                // The frame keeps the Windows cursor: the request is for the client area only.
                Check(CursorOver(HTCAPTION) == arrow_, "The title bar keeps the arrow.");
                Check(CursorOver(HTBOTTOM) == LoadCursorW(nullptr, IDC_SIZENS), "The bottom border keeps its cursor.");
                Check(CursorOver(HTLEFT) == LoadCursorW(nullptr, IDC_SIZEWE), "The left border keeps its cursor.");
                // No request in this Update.
                return;
            case 2:
                Check(CursorOver(HTCLIENT) == arrow_, "An Update without a request returns to the arrow.");
                window_->RequestPointerShape(PointerShape::ResizeVertical);
                return;
            default:
                Check(CursorOver(HTCLIENT) == vertical_, "A new request shows again.");
                window_->RequestPointerShape(PointerShape::ResizeVertical);
                return;
            }
        }
        // The cursor the window sets when Windows asks with the pointer over a part of it (WM_SETCURSOR as a mouse
        // move would send it). The test sends it, so where the real pointer is does not matter.
        [[nodiscard]] HCURSOR CursorOver(const WORD part) const
        {
            SetCursor(nullptr);
            SendMessageW(native_, WM_SETCURSOR, reinterpret_cast<WPARAM>(native_), MAKELPARAM(part, WM_MOUSEMOVE));
            return GetCursor();
        }
        bool &finished_;
        IWindowControl *window_{};
        HWND native_{};
        HCURSOR arrow_{};
        HCURSOR vertical_{};
    };

    // What a run heard of the session ending.
    struct SessionReport
    {
        int endings{};
        // Heard outside the main loop: while the Client was initialized, or after the loop ended.
        bool outsideLoop{};
        // Heard before the window answered the message, each time.
        bool beforeAnswer{};
        bool wentOn{};
    };
    // Sends the window what Windows sends when the session ends and counts what the Client hears.
    class SessionClient final : public IGameClient
    {
      public:
        static constexpr int Endings = 2;

        explicit SessionClient(SessionReport &report) : report_(report)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &) override
        {
            native_ = FindOwnWindow(L"PhantomCore.D3D12.Window");
            // Not Check: the message is sent in this function, and code analysis follows only a throw it can see.
            if (native_ == nullptr)
                throw std::runtime_error("The engine window exists.");
            SendMessageW(native_, WM_ENDSESSION, TRUE, 0);
            report_.outsideLoop = report_.endings != 0;
        }
        bool Update(const UpdateContext &context) override
        {
            Check(context.totalSeconds < 10, "The session checks finish promptly.");
            if (asked_)
            {
                // The run did not end with the session's.
                report_.wentOn = true;
                return false;
            }
            asked_ = true;
            // Windows asks every program first. The game agrees at once and hears nothing yet.
            Check(SendMessageW(native_, WM_QUERYENDSESSION, 0, 0) != FALSE && report_.endings == 0,
                  "The window does not hold a shutdown back.");
            Check(SendMessageW(native_, WM_ENDSESSION, FALSE, 0) == 0 && report_.endings == 0,
                  "An end that was called off tells the Client nothing.");
            report_.beforeAnswer = true;
            for (int count = 1; count <= Endings; ++count)
            {
                const LRESULT answer = SendMessageW(native_, WM_ENDSESSION, TRUE, 0);
                report_.beforeAnswer = report_.beforeAnswer && answer == 0 && report_.endings == count;
            }
            return true;
        }
        void Render(const RenderContext &) override
        {
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void OnSessionEnding() noexcept override
        {
            ++report_.endings;
        }
        void Shutdown() noexcept override
        {
            const int before = report_.endings;
            SendMessageW(native_, WM_ENDSESSION, TRUE, 0);
            report_.outsideLoop = report_.outsideLoop || report_.endings != before;
        }

      private:
        SessionReport &report_;
        HWND native_{};
        bool asked_{};
    };
    // The Client hears of an ending session (WM_ENDSESSION with TRUE) while the main loop runs, before the window
    // answers, every time; the loop goes on. Nothing is heard of a question, of an end that was called off, or outside
    // the loop.
    [[nodiscard]] bool TestSessionEnd()
    {
        SessionReport report;
        int result = 1;
        // A thread of its own starts with an empty message queue.
        std::jthread([&] { result = Run(std::make_unique<SessionClient>(report)); }).join();
        const bool heard = report.endings == SessionClient::Endings && report.beforeAnswer;
        if (result == 0 && heard && report.wentOn && !report.outsideLoop)
            return true;
        std::cout << "The Client must hear of an ending session while the main loop runs, and the loop must go on.\n";
        return false;
    }

    // A window control that cannot change (a run without a window) keeps the IWindowControl defaults.
    class FixedControl final : public IWindowControl
    {
      public:
        [[nodiscard]] WindowResolution ClientSize() const noexcept override { return {1280, 720}; }
        [[nodiscard]] std::variant<std::vector<WindowResolution>, std::string> DisplayResolutions() const override
        {
            return std::vector<WindowResolution>{};
        }
        [[nodiscard]] std::optional<std::string> SetClientSize(WindowResolution) override { return "Fixed."; }
    };

    // The defaults refuse another mode or a position and say why, and then accept what the window already has.
    bool TestDefaultControl()
    {
        FixedControl control;
        const bool modeRefused = control.SetMode(WindowMode::Borderless) == "This window cannot change its mode.";
        const bool modeAccepted = !control.SetMode(WindowMode::Windowed);
        const bool moveRefused = control.SetPosition(WindowPosition{10, 20}) == "This window cannot be moved.";
        const bool placementAccepted = !control.SetPosition(std::nullopt);
        const bool modeKept = modeRefused && modeAccepted;
        const bool placementKept = moveRefused && placementAccepted;
        if (modeKept && placementKept)
            return true;
        std::cout << "The IWindowControl defaults must refuse another mode or a position and then accept the current ones.\n";
        return false;
    }
} // namespace
int TestWindowControl()
{
    if (!TestDefaultControl())
        return 1;
    ResizeReport report;
    const auto result = Run(std::make_unique<ResizeClient>(report));
    const bool completed = report.resized && report.rendered && report.shutdown;
    if (result != 0 || !completed)
        return 1;
    bool pointerFinished = false;
    int pointerResult = 1;
    // A thread of its own starts with an empty message queue; the run above leaves its WM_QUIT in this one.
    std::jthread([&] { pointerResult = Run(std::make_unique<PointerClient>(pointerFinished)); }).join();
    if (pointerResult != 0 || !pointerFinished)
        return 1;
    if (!TestSessionEnd())
        return 1;
    std::cout << "Native Unicode input/IME lifecycle, window resize, window modes and position, display modes, renderer notification, pointer shapes and the session end passed.\n";
    return 0;
}

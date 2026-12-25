#include "Window/Win32Window.h"
#include "Contract/ContractFailure.h"
#include "Input/Win32RawKeys.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <hidusage.h>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>


namespace PhantomCore
{
namespace
{
    constexpr wchar_t WindowClassName[] = L"PhantomCore.D3D12.Window";
    constexpr wchar_t BackdropClassName[] = L"PhantomCore.D3D12.Backdrop";
    constexpr wchar_t CompositionPinClassName[] = L"PhantomCore.D3D12.CompositionPin";
    constexpr DWORD FramedStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    // The system menu and minimize box keep Alt+F4 and taskbar minimize.
    constexpr DWORD FramelessStyle =
        WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;

    // Window coordinates in physical pixels on every monitor (Per-Monitor V2): a client size is the pixels the game
    // draws, the monitor and work area are its real size, and Windows does not stretch the window at 150 %. Set once
    // for the process before its first window; a later call (another window, a manifest that set it) is refused and
    // changes nothing.
    // Whether no two entries of a table have the same key.
    template <class Entry, std::size_t Count, class Key>
    [[nodiscard]] constexpr bool EachOnce(const std::array<Entry, Count>& entries, Key Entry::*key) noexcept
    {
        for (std::size_t i = 0; i < Count; ++i)
        {
            for (std::size_t j = i + 1; j < Count; ++j)
            {
                if (entries[i].*key == entries[j].*key)
                {
                    return false;
                }
            }
        }
        return true;
    }

    void UsePhysicalPixels() noexcept
    {
        static_cast<void>(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));
    }

    // The frame around a client rectangle at a monitor's scale.
    [[nodiscard]] bool AddFrame(RECT& client, const DWORD style, const bool menu, const DWORD extended,
                                const UINT dpi) noexcept
    {
        return AdjustWindowRectExForDpi(&client, style, menu ? TRUE : FALSE, extended, dpi) != FALSE;
    }

    // A client area with something to draw: WM_SIZE reports 0 for a side dragged down to nothing.
    [[nodiscard]] bool IsDrawable(const std::uint32_t width, const std::uint32_t height) noexcept
    {
        return width > 0 && height > 0;
    }

    // Client sizes stay within the D3D12 texture dimension limit (1..16384).
    [[nodiscard]] bool IsSupportedResolution(const WindowResolution size) noexcept
    {
        const bool widthInRange = size.width > 0 && size.width <= 16384;
        const bool heightInRange = size.height > 0 && size.height <= 16384;
        return widthInRange && heightInRange;
    }

    // The backdrop never takes activation; a click on it returns to the game
    // window stored in its user data.
    LRESULT CALLBACK BackdropProcedure(
        const HWND window,
        const UINT message,
        const WPARAM wParam,
        const LPARAM lParam)
    {
        if (message == WM_MOUSEACTIVATE)
        {
            const auto game = reinterpret_cast<HWND>(
                GetWindowLongPtrW(window, GWLP_USERDATA));
            if (game != nullptr)
            {
                SetForegroundWindow(game);
            }
            return MA_NOACTIVATEANDEAT;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }

    [[nodiscard]] bool IsThreadOfThisProcess(const DWORD threadId) noexcept
    {
        const HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, threadId);
        if (thread == nullptr)
        {
            return false;
        }
        const bool own = GetProcessIdOfThread(thread) == GetCurrentProcessId();
        CloseHandle(thread);
        return own;
    }

    [[nodiscard]] bool IsForegroundOfThisProcess() noexcept
    {
        const HWND foreground = GetForegroundWindow();
        if (foreground == nullptr)
        {
            return false;
        }
        DWORD processId{};
        GetWindowThreadProcessId(foreground, &processId);
        return processId == GetCurrentProcessId();
    }

    [[nodiscard]] LONG Width(const RECT& rectangle) noexcept
    {
        return rectangle.right - rectangle.left;
    }

    [[nodiscard]] LONG Height(const RECT& rectangle) noexcept
    {
        return rectangle.bottom - rectangle.top;
    }

    // The value brought into [low, high], or low when the range is empty.
    [[nodiscard]] LONG Clamped(
        const LONG value,
        const LONG low,
        const LONG high) noexcept
    {
        return std::max(low, std::min(value, high));
    }

    // Top-left that centres an extent inside [low, high), never before low.
    [[nodiscard]] LONG Centered(
        const LONG low,
        const LONG high,
        const LONG extent) noexcept
    {
        return low + std::max<LONG>((high - low - extent) / 2, 0);
    }

    // The calling thread's last Win32 error after `operation` failed.
    std::string Win32ErrorText(const char* operation)
    {
        return std::string(operation) + " failed with Win32 error " + std::to_string(GetLastError());
    }

    std::runtime_error MakeWin32Error(const char* operation)
    {
        return std::runtime_error(Win32ErrorText(operation));
    }

    // The thread's keyboard layout, read as each key arrives (the player may switch layouts while playing).
    class CurrentKeyboardLayout final : public IKeyboardLayout
    {
    public:
        [[nodiscard]] std::uint16_t VirtualKeyOfScanCode(const std::uint16_t scanCode,
                                                         const bool extended) const noexcept override
        {
            const UINT code = extended ? (0xE000U | scanCode) : scanCode;
            return static_cast<std::uint16_t>(MapVirtualKeyW(code, MAPVK_VSC_TO_VK_EX));
        }
    };

    // The exact refresh rate of the display mode shown on a GDI device
    // ("\.\DISPLAY1"), or empty when it cannot be read. DEVMODE carries
    // only a whole number (59 for a 59.94 Hz mode); rendering at that
    // number makes the frame deadline drift across the scan about once a
    // second, which shows as a periodic repeated frame.
    std::optional<double> ExactRefreshRate(const wchar_t* gdiDeviceName) noexcept
    {
        UINT32 pathCount = 0;
        UINT32 modeCount = 0;
        if (GetDisplayConfigBufferSizes(
                QDC_ONLY_ACTIVE_PATHS,
                &pathCount,
                &modeCount) != ERROR_SUCCESS)
        {
            return std::nullopt;
        }
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        if (QueryDisplayConfig(
                QDC_ONLY_ACTIVE_PATHS,
                &pathCount,
                paths.data(),
                &modeCount,
                modes.data(),
                nullptr) != ERROR_SUCCESS)
        {
            return std::nullopt;
        }
        paths.resize(pathCount);
        for (const DISPLAYCONFIG_PATH_INFO& path : paths)
        {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header.type =
                DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            source.header.size = sizeof(source);
            source.header.adapterId = path.sourceInfo.adapterId;
            source.header.id = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
                std::wcscmp(source.viewGdiDeviceName, gdiDeviceName) != 0)
            {
                continue;
            }
            const DISPLAYCONFIG_RATIONAL rate =
                path.targetInfo.refreshRate;
            if (rate.Numerator == 0 || rate.Denominator == 0)
            {
                return std::nullopt;
            }
            return static_cast<double>(rate.Numerator) /
                static_cast<double>(rate.Denominator);
        }
        return std::nullopt;
    }
}

Win32Window::~Win32Window()
{
    ReleaseMouseCapture();

    if (window_ != nullptr)
    {
        DestroyWindow(window_);
        window_ = nullptr;
    }
    if (backdrop_ != nullptr)
    {
        DestroyWindow(backdrop_);
        backdrop_ = nullptr;
    }
    // The pin was a child of the game window and went with it.
    compositionPin_ = nullptr;

    if (instance_ != nullptr)
    {
        UnregisterClassW(WindowClassName, instance_);
        UnregisterClassW(BackdropClassName, instance_);
        UnregisterClassW(CompositionPinClassName, instance_);
    }
}

void Win32Window::Initialize(const WindowConfig& config, InputState& input)
{
    UsePhysicalPixels();
    instance_ = GetModuleHandleW(nullptr);
    input_ = Borrowed<InputState>(input);
    LARGE_INTEGER performanceCounterFrequency{};
    // Windows XP and later never fail it: a failure is a broken system, not a state of this PC.
    if (!QueryPerformanceFrequency(&performanceCounterFrequency))
        FailContract(Win32ErrorText("QueryPerformanceFrequency"));
    input_->SetPerformanceCounterFrequency(
        performanceCounterFrequency.QuadPart);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = StaticWindowProcedure;
    windowClass.hInstance = instance_;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = WindowClassName;

    if (RegisterClassExW(&windowClass) == 0)
    {
        const DWORD error = GetLastError();
        if (error != ERROR_CLASS_ALREADY_EXISTS)
        {
            // style-allow(throw): a start failure on the player's PC is a real error; Run reports it.
            throw MakeWin32Error("RegisterClassExW");
        }
    }

    // The system cursor of each PointerShape, in the enum's order (the IDC_ names are casts, so not constexpr).
    const std::array<LPCWSTR, std::tuple_size_v<decltype(pointerCursors_)>> pointerCursorNames{IDC_ARROW, IDC_SIZENS};
    static_assert(pointerCursorNames.size() == static_cast<std::size_t>(PointerShape::ResizeVertical) + 1,
                  "One system cursor per PointerShape.");
    for (std::size_t shape = 0; shape < pointerCursorNames.size(); ++shape)
    {
        pointerCursors_[shape] = LoadCursorW(nullptr, pointerCursorNames[shape]);
        if (pointerCursors_[shape] == nullptr) // A missing system cursor is a broken Windows install.
            FailContract(Win32ErrorText("LoadCursorW"));
    }

    WNDCLASSEXW backdropClass{};
    backdropClass.cbSize = sizeof(backdropClass);
    backdropClass.lpfnWndProc = BackdropProcedure;
    backdropClass.hInstance = instance_;
    backdropClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    backdropClass.hbrBackground =
        static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    backdropClass.lpszClassName = BackdropClassName;
    if (RegisterClassExW(&backdropClass) == 0 &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        // style-allow(throw): a start failure on the player's PC is a real error; Run reports it.
        throw MakeWin32Error("RegisterClassExW");
    }

    WNDCLASSEXW pinClass{};
    pinClass.cbSize = sizeof(pinClass);
    pinClass.lpfnWndProc = DefWindowProcW;
    pinClass.hInstance = instance_;
    pinClass.hbrBackground =
        static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    pinClass.lpszClassName = CompositionPinClassName;
    if (RegisterClassExW(&pinClass) == 0 &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        // style-allow(throw): a start failure on the player's PC is a real error; Run reports it.
        throw MakeWin32Error("RegisterClassExW");
    }

    RECT windowRectangle{
        0,
        0,
        static_cast<LONG>(config.clientWidth),
        static_cast<LONG>(config.clientHeight)};

    // The first size uses the system scale; Place sizes the frame again for the monitor the window is on.
    constexpr DWORD windowStyle = FramedStyle;
    if (!AddFrame(windowRectangle, windowStyle, false, 0, GetDpiForSystem()))
    {
        // style-allow(throw): a start failure on the player's PC is a real error; Run reports it.
        throw MakeWin32Error("AdjustWindowRectExForDpi");
    }

    window_ = CreateWindowExW(
        0,
        WindowClassName,
        config.title.c_str(),
        windowStyle,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        windowRectangle.right - windowRectangle.left,
        windowRectangle.bottom - windowRectangle.top,
        nullptr,
        nullptr,
        instance_,
        this);

    if (window_ == nullptr)
    {
        // style-allow(throw): a start failure on the player's PC is a real error; Run reports it.
        throw MakeWin32Error("CreateWindowExW");
    }

    clientWidth_ = config.clientWidth;
    clientHeight_ = config.clientHeight;
    textInput_.Initialize(window_, input);
    RegisterRawInputDevices();
    RefreshDisplayRate();

    // The window was created framed at the default position. Place it for
    // the requested mode and position, or without a frame when its size
    // covers the monitor.
    placement_ = config.position;
    if (auto placementError = Place({config.clientWidth, config.clientHeight}, config.mode))
    {
        // style-allow(throw): a start failure on the player's PC is a real error; Run reports it.
        throw std::runtime_error(*placementError);
    }

    ShowWindow(window_, config.visible ? SW_SHOW : SW_HIDE);
    UpdateWindow(window_);
    UpdateBackdrop();
    // WM_ACTIVATEAPP keeps this current from here on.
    visible_ = config.visible;
    processInFront_ = IsForegroundOfThisProcess();
}

bool Win32Window::PumpMessages()
{
    // Transient input data belongs to one engine Update.  Held state is
    // intentionally preserved by InputState::BeginUpdate.
    input_->BeginUpdate();

    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
    {
        if (message.message == WM_QUIT)
        {
            return false;
        }

        TranslateMessage(&message);
        DispatchMessageW(&message);
        if (input_->eventStorageFailed_)
            // style-allow(throw): no memory for the input stream is a real error; a gap must not reach the Client.
            throw std::runtime_error("Unable to retain the complete timestamped input stream.");
    }

    // UI placement needs an absolute client-space snapshot. Raw Input is
    // still used for button transitions, deltas, and QPC timestamps.
    UpdateMousePosition();

    return true;
}

void Win32Window::ListenForSessionEnd(IWindowSessionListener* const listener) noexcept
{
    sessionListener_ = listener;
}

void Win32Window::SetTitle(const std::wstring& title) const noexcept
{
    if (window_ != nullptr)
    {
        SetWindowTextW(window_, title.c_str());
    }
}

WindowResolution Win32Window::ClientSize() const noexcept
{
    return {clientWidth_, clientHeight_};
}

std::variant<std::vector<WindowResolution>, std::string> Win32Window::DisplayResolutions() const
{
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor))
        return Win32ErrorText("GetMonitorInfoW");
    std::vector<WindowResolution> result;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    for (DWORD index = 0; EnumDisplaySettingsW(monitor.szDevice, index, &mode); ++index)
    {
        const WindowResolution size{mode.dmPelsWidth, mode.dmPelsHeight};
        if (IsSupportedResolution(size) && std::ranges::find(result, size) == result.end())
            result.push_back(size);
    }
    std::ranges::sort(result, [](auto a, auto b)
                      { return a.width < b.width || (a.width == b.width && a.height < b.height); });
    return result;
}

std::optional<std::string> Win32Window::SetClientSize(WindowResolution size)
{
    // Match the D3D12 texture dimension limit before converting to LONG.
    if (!window_ || !IsSupportedResolution(size))
        return "Window dimensions must be within 1..16384 pixels.";
    return Place(size, mode_);
}

WindowMode Win32Window::Mode() const noexcept
{
    return mode_;
}

std::optional<std::string> Win32Window::SetMode(const WindowMode mode)
{
    if (!window_)
        return "The window is closed.";
    return Place(ClientSize(), mode);
}

std::optional<WindowResolution> Win32Window::MonitorSize() const noexcept
{
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!window_ || !GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor))
        return std::nullopt;
    return WindowResolution{static_cast<std::uint32_t>(Width(monitor.rcMonitor)),
                            static_cast<std::uint32_t>(Height(monitor.rcMonitor))};
}

WindowPosition Win32Window::Position() const noexcept
{
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    POINT origin{};
    const bool measured = window_ && ClientToScreen(window_, &origin) &&
                          GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor);
    if (!measured)
        return {};
    return {origin.x - monitor.rcMonitor.left, origin.y - monitor.rcMonitor.top};
}

std::optional<std::string> Win32Window::SetPosition(const std::optional<WindowPosition> position)
{
    if (!window_)
        return "The window is closed.";
    const auto previous = placement_;
    placement_ = position;
    auto problem = Place(ClientSize(), mode_);
    if (problem)
        placement_ = previous;
    return problem;
}

std::optional<WindowPosition> Win32Window::TakeUserMove() noexcept
{
    return std::exchange(userMove_, std::nullopt);
}

std::optional<RECT> Win32Window::FramedClient(const UINT dpi) const noexcept
{
    const auto style = static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_STYLE));
    const auto extended = static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_EXSTYLE));
    RECT outer{0, 0, static_cast<LONG>(clientWidth_), static_cast<LONG>(clientHeight_)};
    if (!AddFrame(outer, style, GetMenu(window_) != nullptr, extended, dpi))
        return std::nullopt;
    return outer;
}

// Gives the window the frame and position its mode asks for:
// - a client size that covers the monitor, in either mode: no frame, at the monitor's top-left;
// - a remembered position (SetPosition, a finished drag): the client area goes there, brought inside
//   the monitor (no frame) or the work area (framed) when it does not fit;
// - otherwise Borderless: no frame, centred on the monitor;
// - otherwise Windowed: framed. It stays where it is while it fits the work area and is centred there
//   otherwise, so the title bar never ends up off screen.
std::optional<std::string> Win32Window::Place(const WindowResolution size, const WindowMode mode)
{
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor))
        return Win32ErrorText("GetMonitorInfoW");
    const RECT &screen = monitor.rcMonitor;
    const RECT &work = monitor.rcWork;
    const auto width = static_cast<LONG>(size.width);
    const auto height = static_cast<LONG>(size.height);
    const bool coversMonitor = width >= Width(screen) && height >= Height(screen);
    const bool framed = mode == WindowMode::Windowed && !coversMonitor;

    const auto oldStyle = static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_STYLE));
    const bool wasFramed = (oldStyle & WS_CAPTION) == WS_CAPTION;
    const DWORD style = (framed ? FramedStyle : FramelessStyle) | (oldStyle & WS_VISIBLE);
    RECT outer{0, 0, width, height};
    const auto extended = static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_EXSTYLE));
    if (!AddFrame(outer, style, GetMenu(window_) != nullptr, extended, GetDpiForWindow(window_)))
        return Win32ErrorText("AdjustWindowRectExForDpi");
    if (IsZoomed(window_))
        ShowWindow(window_, SW_RESTORE);

    LONG left = coversMonitor ? screen.left : Centered(screen.left, screen.right, Width(outer));
    LONG top = coversMonitor ? screen.top : Centered(screen.top, screen.bottom, Height(outer));
    if (framed)
    {
        RECT current{};
        const bool hasPosition = wasFramed && GetWindowRect(window_, &current);
        const bool fitsAcross = current.left >= work.left && current.left + Width(outer) <= work.right;
        const bool fitsDown = current.top >= work.top && current.top + Height(outer) <= work.bottom;
        const bool keepPosition = hasPosition && fitsAcross && fitsDown;
        left = keepPosition ? current.left : Centered(work.left, work.right, Width(outer));
        top = keepPosition ? current.top : Centered(work.top, work.bottom, Height(outer));
    }
    if (placement_ && !coversMonitor)
    {
        // outer.left and outer.top are the frame's offsets from the client
        // origin: zero without a frame, negative with one.
        const RECT &bounds = framed ? work : screen;
        left = Clamped(screen.left + placement_->x + outer.left, bounds.left, bounds.right - Width(outer));
        top = Clamped(screen.top + placement_->y + outer.top, bounds.top, bounds.bottom - Height(outer));
    }

    // The mode is published before the move so the size and position
    // messages it sends already see the new mode.
    const WindowMode previousMode = mode_;
    mode_ = mode;
    SetWindowLongPtrW(window_, GWL_STYLE, static_cast<LONG_PTR>(style));
    if (!SetWindowPos(window_, nullptr, left, top, Width(outer), Height(outer),
                      SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED))
    {
        auto problem = Win32ErrorText("SetWindowPos");
        mode_ = previousMode;
        SetWindowLongPtrW(window_, GWL_STYLE, static_cast<LONG_PTR>(oldStyle));
        SetWindowPos(window_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        return problem;
    }
    UpdateBackdrop();
    UpdateCompositionPin(coversMonitor);
    return std::nullopt;
}

// A window that covers its monitor alone is shown without the desktop
// compositor, and then presents can tear. One visible child pixel in the
// bottom-right corner keeps such a window composed like any other window, so
// a monitor-sized picture never tears. The pixel is black, takes no input and
// is hidden again when the window stops covering the monitor.
void Win32Window::UpdateCompositionPin(const bool coversMonitor) noexcept
{
    if (window_ == nullptr)
    {
        return;
    }
    if (!coversMonitor)
    {
        if (compositionPin_ != nullptr)
        {
            ShowWindow(compositionPin_, SW_HIDE);
        }
        return;
    }
    RECT client{};
    if (!GetClientRect(window_, &client))
    {
        return;
    }
    if (compositionPin_ == nullptr)
    {
        // Disabled, so pointer messages over the pixel go to the game window.
        compositionPin_ = CreateWindowExW(
            0,
            CompositionPinClassName,
            L"",
            WS_CHILD | WS_DISABLED,
            0,
            0,
            1,
            1,
            window_,
            nullptr,
            instance_,
            nullptr);
        if (compositionPin_ == nullptr)
        {
            return;
        }
    }
    SetWindowPos(compositionPin_, HWND_TOP, client.right - 1, client.bottom - 1, 1, 1,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

// Shows the black backdrop directly behind a visible Borderless window that
// leaves part of its monitor uncovered, and hides it otherwise.
void Win32Window::UpdateBackdrop() noexcept
{
    const bool unused = mode_ != WindowMode::Borderless && backdrop_ == nullptr;
    if (window_ == nullptr || unused)
    {
        return;
    }
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    RECT client{};
    const bool measured =
        GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor) &&
        GetClientRect(window_, &client);
    const RECT &screen = monitor.rcMonitor;
    const bool shown = IsWindowVisible(window_) && !IsIconic(window_);
    const bool uncovered = Width(client) < Width(screen) || Height(client) < Height(screen);
    const bool needed = mode_ == WindowMode::Borderless && measured && shown;
    if (!needed || !uncovered)
    {
        if (backdrop_ != nullptr)
        {
            ShowWindow(backdrop_, SW_HIDE);
        }
        return;
    }
    if (backdrop_ == nullptr)
    {
        backdrop_ = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            BackdropClassName,
            L"",
            WS_POPUP,
            screen.left,
            screen.top,
            Width(screen),
            Height(screen),
            nullptr,
            nullptr,
            instance_,
            nullptr);
        if (backdrop_ == nullptr)
        {
            return;
        }
        SetWindowLongPtrW(backdrop_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window_));
    }
    // Inserting after the game window keeps the backdrop directly behind it.
    SetWindowPos(backdrop_, window_, screen.left, screen.top, Width(screen), Height(screen),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

HWND Win32Window::Handle() const noexcept
{
    return window_;
}

ITextInputHost& Win32Window::TextInputHost() noexcept
{
    return textInput_;
}

std::uint32_t Win32Window::ClientWidth() const noexcept
{
    return clientWidth_;
}

std::uint32_t Win32Window::ClientHeight() const noexcept
{
    return clientHeight_;
}

bool Win32Window::IsMinimized() const noexcept
{
    return minimized_;
}

bool Win32Window::IsInBackground() const noexcept
{
    return visible_ && !processInFront_;
}

double Win32Window::RefreshRateHz() const noexcept
{
    return refreshRateHz_;
}

std::optional<WindowSize> Win32Window::ConsumeResize() noexcept
{
    return std::exchange(pendingResize_, std::nullopt);
}

std::optional<double> Win32Window::ConsumeRefreshRateChange() noexcept
{
    return std::exchange(pendingRefreshRateHz_, std::nullopt);
}

LRESULT CALLBACK Win32Window::StaticWindowProcedure(
    const HWND window,
    const UINT message,
    const WPARAM wParam,
    const LPARAM lParam)
{
    Win32Window* self = nullptr;

    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<Win32Window*>(create->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(
            window,
            GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(self));
    }
    else
    {
        self = reinterpret_cast<Win32Window*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
    }

    if (self != nullptr)
    {
        return self->WindowProcedure(message, wParam, lParam);
    }

    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT Win32Window::WindowProcedure(
    const UINT message,
    const WPARAM wParam,
    const LPARAM lParam)
{
    if (const std::optional<LRESULT> handled = textInput_.HandleMessage(message, wParam, lParam); handled.has_value())
    {
        return *handled;
    }
    // The messages this window handles, each once. A message with no handler here, or whose handler leaves it to
    // Windows, gets default processing.
    static constexpr std::array<MessageHandler, 13> handlers{{
        {WM_INPUT, &Win32Window::OnInput},
        {WM_ACTIVATEAPP, &Win32Window::OnActivateApp},
        {WM_SIZE, &Win32Window::OnSize},
        {WM_DISPLAYCHANGE, &Win32Window::OnDisplayChange},
        {WM_GETDPISCALEDSIZE, &Win32Window::OnGetDpiScaledSize},
        {WM_DPICHANGED, &Win32Window::OnDpiChanged},
        {WM_WINDOWPOSCHANGED, &Win32Window::OnWindowPosChanged},
        {WM_EXITSIZEMOVE, &Win32Window::OnExitSizeMove},
        {WM_SYSCOMMAND, &Win32Window::OnSysCommand},
        {WM_SETCURSOR, &Win32Window::OnSetCursor},
        {WM_ENDSESSION, &Win32Window::OnEndSession},
        {WM_CLOSE, &Win32Window::OnClose},
        {WM_DESTROY, &Win32Window::OnDestroy},
    }};
    static_assert(EachOnce(handlers, &MessageHandler::message), "A message has one handler.");
    for (const MessageHandler& handler : handlers)
    {
        if (handler.message == message)
        {
            if (const std::optional<LRESULT> handled = (this->*handler.handle)(wParam, lParam); handled.has_value())
            {
                return *handled;
            }
            break;
        }
    }

    return DefWindowProcW(window_, message, wParam, lParam);
}

std::optional<LRESULT> Win32Window::OnInput(const WPARAM wParam, const LPARAM lParam)
{
    ProcessRawInput(reinterpret_cast<HRAWINPUT>(lParam));
    UpdateMouseCapture();
    // Foreground Raw Input requires default processing to release system resources.
    if (GET_RAWINPUT_CODE_WPARAM(wParam) == RIM_INPUT)
    {
        DefWindowProcW(window_, WM_INPUT, wParam, lParam);
    }
    return 0;
}

std::optional<LRESULT> Win32Window::OnActivateApp(const WPARAM wParam, const LPARAM lParam)
{
    // On deactivation lParam is the thread that owns the window being
    // activated; a window of another thread of this process still counts
    // as this program being in front.
    processInFront_ = wParam != FALSE || IsThreadOfThisProcess(static_cast<DWORD>(lParam));
    if (wParam == FALSE)
    {
        input_->Reset();
        ReleaseMouseCapture();
    }
    textInput_.OnActivateApp(wParam != FALSE);
    return 0;
}

std::optional<LRESULT> Win32Window::OnSize(const WPARAM wParam, const LPARAM lParam)
{
    minimized_ = wParam == SIZE_MINIMIZED;
    const auto width = static_cast<std::uint32_t>(LOWORD(lParam));
    const auto height = static_cast<std::uint32_t>(HIWORD(lParam));
    // A minimized window, or a client area dragged down to nothing (the bottom edge up to the title bar), keeps
    // its last size and resize: ClientSize is never empty, and Run never sends an empty size.
    if (!minimized_ && IsDrawable(width, height))
    {
        clientWidth_ = width;
        clientHeight_ = height;
        pendingResize_ = WindowSize{width, height};
    }
    return 0;
}

std::optional<LRESULT> Win32Window::OnDisplayChange(WPARAM, LPARAM)
{
    // The same monitor may now run a mode with the same whole-number rate.
    rateMonitor_ = nullptr;
    RefreshDisplayRate();
    // The monitor may have a new size: centre or fill it again.
    if (!IsIconic(window_) && !IsZoomed(window_))
    {
        static_cast<void>(Place(ClientSize(), mode_));
    }
    return std::nullopt;
}

std::optional<LRESULT> Win32Window::OnGetDpiScaledSize(const WPARAM wParam, const LPARAM lParam)
{
    // Asked before a scale change (also while the user drags the window to another monitor): the size for the
    // new scale is the same client with that scale's frame, so the suggested rectangle in WM_DPICHANGED is
    // already right and the dragged title bar stays under the cursor.
    const std::optional<RECT> outer = FramedClient(static_cast<UINT>(wParam));
    if (!outer)
        return FALSE;
    SIZE& size = *reinterpret_cast<SIZE*>(lParam);
    size = SIZE{Width(*outer), Height(*outer)};
    return TRUE;
}

std::optional<LRESULT> Win32Window::OnDpiChanged(const WPARAM wParam, const LPARAM lParam)
{
    // The window reached a monitor with another scale. The client keeps its pixel size (the game's resolution);
    // only the frame follows the new scale. The suggested rectangle gives where Windows wants it.
    const RECT& suggested = *reinterpret_cast<const RECT*>(lParam);
    const std::optional<RECT> outer = FramedClient(HIWORD(wParam));
    if (outer)
    {
        SetWindowPos(window_, nullptr, suggested.left, suggested.top, Width(*outer), Height(*outer),
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return 0;
}

std::optional<LRESULT> Win32Window::OnWindowPosChanged(WPARAM, LPARAM)
{
    RefreshDisplayRate();
    // Keeps the backdrop behind the game window when it is raised,
    // minimized or restored.
    UpdateBackdrop();
    return std::nullopt;
}

std::optional<LRESULT> Win32Window::OnExitSizeMove(WPARAM, LPARAM)
{
    // The user dropped the framed window somewhere: remember it so later
    // size and mode changes keep it, and let the Client save it.
    if (mode_ == WindowMode::Windowed && !IsZoomed(window_))
    {
        placement_ = Position();
        userMove_ = placement_;
    }
    return std::nullopt;
}

std::optional<LRESULT> Win32Window::OnSysCommand(const WPARAM wParam, const LPARAM lParam)
{
    // Alt or F10 alone would enter the modal window-menu loop, which stops the game loop until the
    // menu is dismissed; games keep Alt as a modifier (for example Alt+wheel, Alt with -/+). Alt with
    // another character key names it in lParam, and default processing then looks for a menu mnemonic
    // and beeps when there is none. Only Alt+Space still opens the system menu. Alt+F4 (SC_CLOSE) and
    // Alt+Tab (the shell) do not come through here.
    if ((wParam & 0xFFF0) == SC_KEYMENU && lParam != VK_SPACE)
        return 0;
    return std::nullopt;
}

std::optional<LRESULT> Win32Window::OnSetCursor(WPARAM, const LPARAM lParam)
{
    if (LOWORD(lParam) == HTCLIENT)
    {
        SetCursor(PointerCursor());
        return TRUE;
    }
    return std::nullopt;
}

// WM_QUERYENDSESSION is left to Windows, which agrees at once: the game never holds a shutdown back. This comes after
// every program answered. wParam is FALSE when the end was called off, and then nothing happened.
std::optional<LRESULT> Win32Window::OnEndSession(const WPARAM wParam, LPARAM)
{
    if (wParam != FALSE && sessionListener_ != nullptr)
        sessionListener_->OnSessionEnding();
    return 0;
}

std::optional<LRESULT> Win32Window::OnClose(WPARAM, LPARAM)
{
    DestroyWindow(window_);
    return 0;
}

std::optional<LRESULT> Win32Window::OnDestroy(WPARAM, LPARAM)
{
    textInput_.Detach();
    ReleaseMouseCapture();
    if (backdrop_ != nullptr)
    {
        DestroyWindow(backdrop_);
        backdrop_ = nullptr;
    }
    compositionPin_ = nullptr;
    window_ = nullptr;
    PostQuitMessage(0);
    return 0;
}

void Win32Window::RegisterRawInputDevices()
{
    const std::array devices{
        RAWINPUTDEVICE{
            HID_USAGE_PAGE_GENERIC,
            HID_USAGE_GENERIC_KEYBOARD,
            0,
            window_},
        RAWINPUTDEVICE{
            HID_USAGE_PAGE_GENERIC,
            HID_USAGE_GENERIC_MOUSE,
            0,
            window_}};

    if (!::RegisterRawInputDevices(
            devices.data(),
            static_cast<UINT>(devices.size()),
            sizeof(RAWINPUTDEVICE)))
    {
        // style-allow(throw): a start failure on the player's PC is a real error; Run reports it.
        throw MakeWin32Error("RegisterRawInputDevices");
    }
}

void Win32Window::ProcessRawInput(const HRAWINPUT rawInputHandle)
{
    // Timestamp at message processing time with the same QPC source used
    // by Engine's clock.  Rhythm judgement should consume InputState's
    // ordered event stream rather than infer timing from rendered frames.
    LARGE_INTEGER timestamp{};
    QueryPerformanceCounter(&timestamp);

    RAWINPUT input{};
    UINT size = sizeof(input);
    if (GetRawInputData(
            rawInputHandle,
            RID_INPUT,
            &input,
            &size,
            sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1))
    {
        return;
    }

    if (input.header.dwType == RIM_TYPEKEYBOARD)
    {
        ProcessRawKeyboard(input.data.keyboard, timestamp.QuadPart);
    }
    else if (input.header.dwType == RIM_TYPEMOUSE)
    {
        ProcessRawMouse(input.data.mouse, timestamp.QuadPart);
    }
}

void Win32Window::ProcessRawKeyboard(
    const RAWKEYBOARD& keyboard,
    const std::int64_t timestamp)
{
    // Windows uses 0xFF for a fake key that should not enter application
    // state. Normalize the key (Win32RawKeys) before storing the Virtual-Key value.
    if (keyboard.VKey == 0xFF)
    {
        return;
    }

    const CurrentKeyboardLayout layout;
    const RawKeyReport report{keyboard.VKey, keyboard.MakeCode, (keyboard.Flags & RI_KEY_E0) != 0};
    const std::uint16_t key = NormalizeRawKey(report, layout);
    const bool isDown = (keyboard.Flags & RI_KEY_BREAK) == 0;
    input_->SetKey(key, isDown, timestamp);
}

void Win32Window::ProcessRawMouse(
    const RAWMOUSE& mouse,
    const std::int64_t timestamp)
{
    if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
    {
        input_->AddMouseDelta(mouse.lLastX, mouse.lLastY, timestamp);
    }

    const USHORT flags = mouse.usButtonFlags;
    const auto updateButton =
        [this, flags, timestamp](
            const USHORT downFlag,
            const USHORT upFlag,
            const MouseButton button)
    {
        if ((flags & downFlag) != 0)
        {
            input_->SetMouseButton(button, true, timestamp);
        }
        if ((flags & upFlag) != 0)
        {
            input_->SetMouseButton(button, false, timestamp);
        }
    };

    updateButton(
        RI_MOUSE_LEFT_BUTTON_DOWN,
        RI_MOUSE_LEFT_BUTTON_UP,
        MouseButton::Left);
    updateButton(
        RI_MOUSE_RIGHT_BUTTON_DOWN,
        RI_MOUSE_RIGHT_BUTTON_UP,
        MouseButton::Right);
    updateButton(
        RI_MOUSE_MIDDLE_BUTTON_DOWN,
        RI_MOUSE_MIDDLE_BUTTON_UP,
        MouseButton::Middle);
    updateButton(
        RI_MOUSE_BUTTON_4_DOWN,
        RI_MOUSE_BUTTON_4_UP,
        MouseButton::X1);
    updateButton(
        RI_MOUSE_BUTTON_5_DOWN,
        RI_MOUSE_BUTTON_5_UP,
        MouseButton::X2);

    if ((flags & RI_MOUSE_WHEEL) != 0)
    {
        const auto wheelDelta = static_cast<SHORT>(mouse.usButtonData);
        input_->AddMouseWheel(
            static_cast<float>(wheelDelta) /
                static_cast<float>(WHEEL_DELTA),
            timestamp);
    }
}

void Win32Window::UpdateMouseCapture()
{
    // Right-button look captures the cursor to the client rectangle; Raw
    // Input still supplies relative movement while the cursor is hidden.
    const bool shouldCapture =
        input_->IsMouseButtonDown(MouseButton::Right);

    if (shouldCapture == mouseCaptured_)
    {
        return;
    }

    if (!shouldCapture)
    {
        ReleaseMouseCapture();
        return;
    }

    SetCapture(window_);

    RECT clientRectangle{};
    if (GetClientRect(window_, &clientRectangle))
    {
        POINT upperLeft{clientRectangle.left, clientRectangle.top};
        POINT lowerRight{clientRectangle.right, clientRectangle.bottom};
        ClientToScreen(window_, &upperLeft);
        ClientToScreen(window_, &lowerRight);
        const RECT screenRectangle{
            upperLeft.x,
            upperLeft.y,
            lowerRight.x,
            lowerRight.y};
        ClipCursor(&screenRectangle);
    }

    mouseCaptured_ = true;
}

void Win32Window::ReleaseMouseCapture()
{
    if (!mouseCaptured_)
    {
        return;
    }

    ClipCursor(nullptr);
    if (GetCapture() == window_)
    {
        ReleaseCapture();
    }
    mouseCaptured_ = false;
}

void Win32Window::RequestPointerShape(const PointerShape shape) noexcept
{
    requestedPointer_ = shape;
}

void Win32Window::ShowRequestedPointer() noexcept
{
    const PointerShape shape = std::exchange(requestedPointer_, PointerShape::Arrow);
    if (shape == pointer_)
        return;
    pointer_ = shape;
    // Windows asks again (WM_SETCURSOR) only when the pointer moves, so a pointer resting over the client area
    // changes now. Over the frame or another window the next WM_SETCURSOR over the client area shows it.
    if (PointerOverClient())
        SetCursor(PointerCursor());
}

bool Win32Window::PointerOverClient() const noexcept
{
    POINT point{};
    // WindowFromPoint skips the disabled composition pin and finds this window under it.
    if (window_ == nullptr || !GetCursorPos(&point) || WindowFromPoint(point) != window_)
        return false;
    RECT client{};
    if (!ScreenToClient(window_, &point) || !GetClientRect(window_, &client))
        return false;
    return PtInRect(&client, point) != FALSE;
}

HCURSOR Win32Window::PointerCursor() const noexcept
{
    // Right-button look hides the pointer; Raw Input still supplies the movement.
    if (mouseCaptured_)
        return nullptr;
    return pointerCursors_[static_cast<std::size_t>(pointer_)];
}

void Win32Window::UpdateMousePosition() noexcept
{
    if (window_ == nullptr || input_ == nullptr)
    {
        return;
    }

    POINT point{};
    RECT clientRectangle{};
    if (!GetCursorPos(&point) ||
        !ScreenToClient(window_, &point) ||
        !GetClientRect(window_, &clientRectangle))
    {
        input_->SetMousePosition(0, 0, false);
        return;
    }

    const bool inside =
        point.x >= clientRectangle.left && point.x < clientRectangle.right &&
        point.y >= clientRectangle.top && point.y < clientRectangle.bottom;
    input_->SetMousePosition(point.x, point.y, inside);
}

void Win32Window::RefreshDisplayRate() noexcept
{
    if (window_ == nullptr)
    {
        return;
    }

    const HMONITOR monitor = MonitorFromWindow(
        window_,
        MONITOR_DEFAULTTONEAREST);

    MONITORINFOEXW monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    DEVMODEW displayMode{};
    displayMode.dmSize = sizeof(displayMode);

    const bool hasMode =
        GetMonitorInfoW(monitor, &monitorInfo) &&
        EnumDisplaySettingsExW(
            monitorInfo.szDevice,
            ENUM_CURRENT_SETTINGS,
            &displayMode,
            0);
    const DWORD nominalRate = hasMode ? displayMode.dmDisplayFrequency : 0;

    // Window moves arrive here often. The exact rate is queried again only
    // when the monitor or its mode changed.
    if (monitor == rateMonitor_ && nominalRate == nominalRateHz_)
    {
        return;
    }
    rateMonitor_ = monitor;
    nominalRateHz_ = nominalRate;

    double newRate = 60.0;
    if (nominalRate > 1)
    {
        newRate = static_cast<double>(nominalRate);
        const std::optional<double> exactRate = ExactRefreshRate(monitorInfo.szDevice);
        // Trust the exact value only when it agrees with the mode Windows
        // reports for this monitor.
        if (exactRate.has_value() && std::abs(*exactRate - newRate) < 1.0)
        {
            newRate = *exactRate;
        }
    }

    if (newRate != refreshRateHz_)
    {
        refreshRateHz_ = newRate;
        pendingRefreshRateHz_ = newRate;
    }
}

} // namespace PhantomCore

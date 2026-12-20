#pragma once

#include "System/Borrowed.h"

#include <Contract/ContractFailure.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>


namespace PhantomCore
{
struct WindowResolution
{
    std::uint32_t width{}, height{};
    bool operator==(const WindowResolution &) const = default;
};

// Where the client area (the game picture) sits: its top-left corner in
// pixels from the top-left corner of the monitor the window is on.
struct WindowPosition
{
    std::int32_t x{}, y{};
    bool operator==(const WindowPosition &) const = default;
};

// How the game window sits on its monitor. The client size is the game
// picture in both modes.
enum class WindowMode : std::uint8_t
{
    // Title bar and border. A client size that covers the whole monitor is
    // shown without them, so that size fills the screen.
    Windowed,
    // No title bar or border. The picture is centred on the monitor and a
    // black backdrop covers the rest of that monitor.
    Borderless,
};

// The mouse pointer's look over the client area.
enum class PointerShape : std::uint8_t
{
    Arrow,
    // Up-and-down arrow, for dragging a boundary between areas stacked one above the other.
    ResizeVertical,
};

// The window's client size (the game picture) now: a live query, so code laying out for the window reads it when
// it lays out instead of keeping a copy that a resolution change makes stale. EngineServices::window lends it.
// Never empty: a minimized window, or one whose client area is dragged down to nothing, keeps its last size.
class IWindowSize
{
  public:
    virtual ~IWindowSize() = default;
    [[nodiscard]] virtual WindowResolution ClientSize() const noexcept = 0;
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

  private:
    // In the interface, so every implementation lends itself; checked after the implementation's members are gone.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

// A client size that changes only when told: for runs without a window and for tests, which call SetClientSize
// where a window would be resized (and then OnResize, as Run does). Like a window it is never empty.
class FixedWindowSize final : public IWindowSize
{
  public:
    // An empty size is a caller's mistake, not a window state: FailContract.
    explicit FixedWindowSize(const WindowResolution size) : size_(size)
    {
        if (IsEmpty(size))
            FailContract("A window client size is never empty.");
    }
    [[nodiscard]] WindowResolution ClientSize() const noexcept override { return size_; }
    // Keeps the last size and returns false for an empty one, as a window keeps it. Unlike the constructor it does
    // not end the process: a resize to nothing is what a window can be asked for (see Win32Window), a size to start from is not.
    bool SetClientSize(const WindowResolution size) noexcept
    {
        if (IsEmpty(size))
            return false;
        size_ = size;
        return true;
    }

  private:
    [[nodiscard]] static bool IsEmpty(const WindowResolution size) noexcept { return size.width == 0 || size.height == 0; }
    WindowResolution size_;
};

// Run owns this service. Calls belong to the game-loop thread; resize
// notifications reach the renderer and Client on the next loop iteration.
class IWindowControl : public IWindowSize
{
  public:
    // The sizes the window's monitor lists, smallest first, or why Windows could not describe the monitor.
    [[nodiscard]] virtual std::variant<std::vector<WindowResolution>, std::string> DisplayResolutions() const = 0;
    // Each setter returns why the window refused the change (it keeps what it had), or nothing once it changed.
    [[nodiscard]] virtual std::optional<std::string> SetClientSize(WindowResolution size) = 0;
    // Optional for offscreen/test implementations, which stay Windowed.
    [[nodiscard]] virtual WindowMode Mode() const noexcept { return WindowMode::Windowed; }
    // Keeps the client size and places the window again for the new mode.
    [[nodiscard]] virtual std::optional<std::string> SetMode(WindowMode mode)
    {
        if (mode == Mode())
            return std::nullopt;
        return "This window cannot change its mode.";
    }
    // Pixel size of the monitor the window is on; empty when there is none.
    [[nodiscard]] virtual std::optional<WindowResolution> MonitorSize() const noexcept { return std::nullopt; }
    // Where the client area is now.
    [[nodiscard]] virtual WindowPosition Position() const noexcept { return {}; }
    // Remembers a position and moves the window there; an empty value forgets
    // it and returns to the default placement of the mode. A position that
    // does not fit is brought to the nearest one that does: Borderless keeps
    // the whole picture on the monitor, Windowed keeps the framed window
    // inside the work area. The remembered position also applies to later
    // size and mode changes.
    [[nodiscard]] virtual std::optional<std::string> SetPosition(std::optional<WindowPosition> position)
    {
        if (!position)
            return std::nullopt;
        return "This window cannot be moved.";
    }
    // Once after the user finished dragging the framed window: where it ended
    // up, remembered like SetPosition. Empty otherwise.
    [[nodiscard]] virtual std::optional<WindowPosition> TakeUserMove() noexcept
    {
        return std::nullopt;
    }
    // The pointer shape over the client area for this Update only. Run shows the last request of an Update after
    // that Update and returns to Arrow after an Update with none, so a shape never outlives the code that asks for
    // it (a hover that ends, a Scene that leaves). The pointer stays hidden while right-button look captures the
    // mouse. Offscreen/test implementations show no pointer and ignore it.
    virtual void RequestPointerShape(PointerShape /*shape*/) noexcept
    {
    }
};

} // namespace PhantomCore

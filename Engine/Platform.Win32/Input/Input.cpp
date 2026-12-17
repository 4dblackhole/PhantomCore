#include "Input/Input.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <utility>


namespace PhantomCore
{
namespace
{
    // Text events of one Update a focused field reserves; more grows the vector like the Raw stream.
    constexpr std::size_t InitialTextEventCapacity = 64;

    constexpr std::size_t ToIndex(const MouseButton button) noexcept
    {
        return static_cast<std::size_t>(button);
    }
}

InputState::InputState()
{
    events_.reserve(256);
}

bool InputState::IsKeyDown(const std::uint16_t virtualKey) const noexcept
{
    return virtualKey < KeyCount && keysDown_[virtualKey];
}

bool InputState::WasKeyPressed(
    const std::uint16_t virtualKey) const noexcept
{
    return virtualKey < KeyCount && keysPressed_[virtualKey];
}

bool InputState::WasKeyReleased(
    const std::uint16_t virtualKey) const noexcept
{
    return virtualKey < KeyCount && keysReleased_[virtualKey];
}

bool InputState::IsMouseButtonDown(const MouseButton button) const noexcept
{
    return mouseButtonsDown_[ToIndex(button)];
}

bool InputState::WasMouseButtonPressed(const MouseButton button) const noexcept
{
    return mouseButtonsPressed_[ToIndex(button)];
}

bool InputState::WasMouseButtonReleased(const MouseButton button) const noexcept
{
    return mouseButtonsReleased_[ToIndex(button)];
}

std::int32_t InputState::MouseDeltaX() const noexcept
{
    return mouseDeltaX_;
}

std::int32_t InputState::MouseDeltaY() const noexcept
{
    return mouseDeltaY_;
}

std::int32_t InputState::MousePositionX() const noexcept
{
    return mousePositionX_;
}

std::int32_t InputState::MousePositionY() const noexcept
{
    return mousePositionY_;
}

bool InputState::IsMouseInsideWindow() const noexcept
{
    return mouseInsideWindow_;
}

float InputState::MouseWheelDelta() const noexcept
{
    return mouseWheelDelta_;
}

std::span<const InputEvent> InputState::Events() const noexcept
{
    return events_;
}

std::span<const TextInputEvent> InputState::TextEvents() const noexcept
{
    return textEvents_;
}

std::int64_t InputState::PerformanceCounterFrequency() const noexcept
{
    return performanceCounterFrequency_;
}

InputState InputState::WithoutKeysOrWheel() const
{
    InputState rest = *this;
    std::ranges::fill(rest.keysPressed_, false);
    std::ranges::fill(rest.keysReleased_, false);
    std::erase_if(rest.events_, [](const InputEvent& event) {
        const InputEventType type = event.Type();
        const bool key = type == InputEventType::KeyPressed || type == InputEventType::KeyReleased;
        return key || type == InputEventType::MouseWheel;
    });
    rest.textEvents_.clear();
    rest.mouseWheelDelta_ = 0.0F;
    return rest;
}

InputState InputState::WithoutPointer() const
{
    InputState rest = *this;
    std::ranges::fill(rest.mouseButtonsDown_, false);
    std::ranges::fill(rest.mouseButtonsPressed_, false);
    std::ranges::fill(rest.mouseButtonsReleased_, false);
    // Every event that is not a key edge comes from the mouse.
    std::erase_if(rest.events_, [](const InputEvent& event) {
        const InputEventType type = event.Type();
        return type != InputEventType::KeyPressed && type != InputEventType::KeyReleased;
    });
    rest.mouseDeltaX_ = 0;
    rest.mouseDeltaY_ = 0;
    rest.mouseInsideWindow_ = false;
    rest.mouseWheelDelta_ = 0.0F;
    return rest;
}

void InputState::BeginUpdate() noexcept
{
    std::ranges::fill(keysPressed_, false);
    std::ranges::fill(keysReleased_, false);
    std::ranges::fill(mouseButtonsPressed_, false);
    std::ranges::fill(mouseButtonsReleased_, false);
    mouseDeltaX_ = 0;
    mouseDeltaY_ = 0;
    mouseInsideWindow_ = false;
    mouseWheelDelta_ = 0.0F;
    events_.clear();
    textEvents_.clear();
    eventStorageFailed_ = false;
}

// Text events stay: a commit or deactivation recorded in this pump still reaches the focused field.
void InputState::Reset() noexcept
{
    std::ranges::fill(keysDown_, false);
    std::ranges::fill(keysPressed_, false);
    std::ranges::fill(keysReleased_, false);
    std::ranges::fill(mouseButtonsDown_, false);
    std::ranges::fill(mouseButtonsPressed_, false);
    std::ranges::fill(mouseButtonsReleased_, false);
    mouseDeltaX_ = 0;
    mouseDeltaY_ = 0;
    mouseInsideWindow_ = false;
    mouseWheelDelta_ = 0.0F;
    events_.clear();
    eventStorageFailed_ = false;
}

void InputState::SetPerformanceCounterFrequency(
    const std::int64_t frequency) noexcept
{
    performanceCounterFrequency_ = frequency;
}

void InputState::SetKey(
    const std::uint16_t virtualKey,
    const bool isDown,
    const std::int64_t timestamp) noexcept
{
    if (virtualKey >= KeyCount)
    {
        return;
    }

    const bool wasDown = keysDown_[virtualKey];
    keysDown_[virtualKey] = isDown;
    keysPressed_[virtualKey] = keysPressed_[virtualKey] || (isDown && !wasDown);
    keysReleased_[virtualKey] = keysReleased_[virtualKey] || (!isDown && wasDown);

    if (isDown != wasDown)
    {
        PushEvent(InputEvent{
            isDown
                ? InputEvent::Kind{InputEvent::KeyPress{virtualKey}}
                : InputEvent::Kind{InputEvent::KeyRelease{virtualKey}},
            timestamp});
    }
}

void InputState::SetMouseButton(
    const MouseButton button,
    const bool isDown,
    const std::int64_t timestamp) noexcept
{
    const std::size_t index = ToIndex(button);
    const bool wasDown = mouseButtonsDown_[index];
    mouseButtonsDown_[index] = isDown;
    mouseButtonsPressed_[index] =
        mouseButtonsPressed_[index] || (isDown && !wasDown);
    mouseButtonsReleased_[index] =
        mouseButtonsReleased_[index] || (!isDown && wasDown);

    if (isDown != wasDown)
    {
        PushEvent(InputEvent{
            isDown
                ? InputEvent::Kind{InputEvent::MouseButtonPress{button}}
                : InputEvent::Kind{InputEvent::MouseButtonRelease{button}},
            timestamp});
    }
}

void InputState::AddMouseDelta(
    const std::int32_t x,
    const std::int32_t y,
    const std::int64_t timestamp) noexcept
{
    mouseDeltaX_ += x;
    mouseDeltaY_ += y;
    if (x != 0 || y != 0)
    {
        PushEvent(InputEvent{InputEvent::MouseMove{x, y}, timestamp});
    }
}

void InputState::AddMouseWheel(
    const float delta,
    const std::int64_t timestamp) noexcept
{
    mouseWheelDelta_ += delta;
    PushEvent(InputEvent{InputEvent::MouseWheel{delta}, timestamp});
}

void InputState::SetMousePosition(
    const std::int32_t x,
    const std::int32_t y,
    const bool insideWindow) noexcept
{
    mousePositionX_ = x;
    mousePositionY_ = y;
    mouseInsideWindow_ = insideWindow;
}

void InputState::PushEvent(const InputEvent& event) noexcept
{
    if (eventStorageFailed_)
        return;
    // Never unwind through the Win32 callback. PumpMessages reports a
    // storage failure before an incomplete stream can reach the Client.
    try
    {
        events_.push_back(event);
    }
    catch (const std::bad_alloc &) // style-allow(catch): no unwinding through the window procedure; PumpMessages throws
    {
        eventStorageFailed_ = true;
    }
    catch (const std::length_error &) // style-allow(catch): as above
    {
        eventStorageFailed_ = true;
    }
}

// Neither change touches events already kept: a router may be reading them while it activates or deactivates
// the host, and BeginUpdate clears them. Reserving while they are empty moves nothing.
void InputState::SetTextRecording(const bool recording) noexcept
{
    textRecording_ = recording;
    if (recording && textEvents_.empty() && textEvents_.capacity() < InitialTextEventCapacity)
    {
        try
        {
            textEvents_.reserve(InitialTextEventCapacity);
        }
        // style-allow(catch): out of memory is reported by PumpMessages, as for the Raw stream
        catch (const std::bad_alloc &)
        {
            eventStorageFailed_ = true;
        }
    }
}

void InputState::PushTextEvent(TextInputEvent event) noexcept
{
    if (!textRecording_ || eventStorageFailed_)
        return;
    // Same rule as PushEvent: the failure surfaces in PumpMessages, outside the window procedure.
    try
    {
        textEvents_.push_back(std::move(event));
    }
    // style-allow(catch): never unwind through the window procedure; PumpMessages reports it
    catch (const std::bad_alloc &)
    {
        eventStorageFailed_ = true;
    }
    // style-allow(catch): as above
    catch (const std::length_error &)
    {
        eventStorageFailed_ = true;
    }
}

} // namespace PhantomCore

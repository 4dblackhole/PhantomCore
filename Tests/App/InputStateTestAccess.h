#pragma once

// Test-only access to InputState's event injection, shared by the tests that need input events; it keeps that
// injection outside the consumer API.

#include "PhantomCore.h"

#include <cstdint>

namespace PhantomCore
{
struct InputStateTestAccess final
{
    static void Begin(InputState &input)
    {
        input.BeginUpdate();
    }
    static void Reset(InputState &input)
    {
        input.Reset();
    }
    static void Move(InputState &input, std::int64_t time)
    {
        input.AddMouseDelta(1, -1, time);
    }
    static void Wheel(InputState &input, std::int64_t time)
    {
        input.AddMouseWheel(1, time);
    }
    static void Key(InputState &input, bool down, std::int64_t time)
    {
        input.SetKey('F', down, time);
    }
    static void KeyOf(InputState &input, std::uint16_t virtualKey, bool down, std::int64_t time)
    {
        input.SetKey(virtualKey, down, time);
    }
    static void Press(InputState &input, std::int64_t time)
    {
        input.SetMouseButton(MouseButton::Left, true, time);
    }
    static void Release(InputState &input, std::int64_t time)
    {
        input.SetMouseButton(MouseButton::Left, false, time);
    }
    static void Point(InputState &input, std::int32_t x, std::int32_t y)
    {
        input.SetMousePosition(x, y, true);
    }
    static void RecordText(InputState &input, bool recording)
    {
        input.SetTextRecording(recording);
    }
    static void Text(InputState &input, char32_t character)
    {
        input.PushTextEvent({TextInputEvent::Character{character}});
    }
};
} // namespace PhantomCore

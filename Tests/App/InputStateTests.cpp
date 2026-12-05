#include "InputStateTests.h"
#include "PhantomCore.h"
#include <iostream>

// Test-only access keeps event injection outside the consumer API.
using namespace PhantomCore;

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


int TestInputState()
{

    InputState input;
    for (int turn = 0; turn < 2; ++turn)
    {
        InputStateTestAccess::Begin(input);
        for (std::int64_t i = 0; i < 1024; ++i)
        {
            InputStateTestAccess::Move(input, 4 * i);
            InputStateTestAccess::Key(input, true, 4 * i + 1);
            InputStateTestAccess::Wheel(input, 4 * i + 2);
            InputStateTestAccess::Key(input, false, 4 * i + 3);
        }
        const auto events = input.Events();
        const bool tappedThisUpdate = input.WasKeyPressed('F') && input.WasKeyReleased('F');
        if (events.size() != 4096 || input.IsKeyDown('F') || !tappedThisUpdate)
            return 1;
        for (std::size_t i = 0; i < events.size(); ++i)
        {
            constexpr std::array types{InputEventType::MouseMoved, InputEventType::KeyPressed,
                                       InputEventType::MouseWheel, InputEventType::KeyReleased};
            if (events[i].Type() != types[i % 4] || events[i].performanceCounterTicks != static_cast<std::int64_t>(i))
                return 1;
        }
    }
    InputStateTestAccess::Key(input, true, 4096);
    InputStateTestAccess::Begin(input);
    const bool edgeThisUpdate = input.WasKeyPressed('F') || input.WasKeyReleased('F');
    if (!input.Events().empty() || !input.IsKeyDown('F') || edgeThisUpdate)
        return 1;
    InputStateTestAccess::Key(input, false, 4097);
    if (input.Events().size() != 1 || input.IsKeyDown('F') || !input.WasKeyReleased('F'))
        return 1;
    InputStateTestAccess::Reset(input);
    if (!input.Events().empty() || input.WasKeyReleased('F'))
        return 1;

    // Text events have their own stream, kept only while a text field records them; the Raw stream is unchanged.
    InputStateTestAccess::Begin(input);
    InputStateTestAccess::Text(input, U'x');
    if (!input.TextEvents().empty())
        return 1;
    InputStateTestAccess::RecordText(input, true);
    for (std::int64_t i = 0; i < 64; ++i)
    {
        InputStateTestAccess::Key(input, true, 2 * i);
        InputStateTestAccess::Text(input, U'a');
        InputStateTestAccess::Key(input, false, 2 * i + 1);
    }
    if (input.Events().size() != 128 || input.TextEvents().size() != 64)
        return 1;
    for (std::size_t i = 0; i < input.Events().size(); ++i)
    {
        if (input.Events()[i].performanceCounterTicks != static_cast<std::int64_t>(i))
            return 1;
    }
    InputStateTestAccess::Reset(input);
    if (input.TextEvents().size() != 64)
        return 1;
    InputStateTestAccess::RecordText(input, false);
    InputStateTestAccess::Text(input, U'b');
    if (input.TextEvents().size() != 64)
        return 1;
    InputStateTestAccess::Begin(input);
    if (!input.TextEvents().empty())
        return 1;

    // The screen behind content that holds the keyboard sees the pointer and held keys, no key edges or wheel.
    InputStateTestAccess::Begin(input);
    InputStateTestAccess::RecordText(input, true);
    InputStateTestAccess::Key(input, true, 1);
    InputStateTestAccess::Text(input, U'f');
    InputStateTestAccess::Move(input, 2);
    InputStateTestAccess::Wheel(input, 3);
    const InputState rest = input.WithoutKeysOrWheel();
    const bool keysGone = !rest.WasKeyPressed('F') && rest.TextEvents().empty() && rest.MouseWheelDelta() == 0.0F;
    const bool pointerKept = rest.IsKeyDown('F') && rest.Events().size() == 1 && rest.MouseDeltaX() == 1;
    if (!keysGone || !pointerKept)
        return 1;
    if (!input.WasKeyPressed('F'))
        return 1;
    std::cout << "Timestamped input: 4096 mixed events, ordered key edges, "
                 "snapshot, capacity reuse, a separate text stream and the key-free copy passed.\n";
    return 0;
}

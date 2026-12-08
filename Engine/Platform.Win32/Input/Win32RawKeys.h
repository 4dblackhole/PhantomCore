#pragma once

// Turns a Raw Input keyboard report into the Virtual-Key the engine stores (InputState keys are physical keys):
// - Shift, Ctrl and Alt become their left or right key (VK_LSHIFT, VK_RCONTROL, ...).
// - An IME mode key that a keyboard layout reports for a character key held with a modifier becomes that character
//   key again. The Korean layout reports Alt+= (scan code 0x0D) as VK_JUNJA, its full/half width toggle, so a game
//   that reads VK_OEM_PLUS never saw Alt+=. Keys that are IME keys themselves (the Korean Han/Eng and Hanja keys,
//   the right Alt and Ctrl on a Korean layout) stay as reported.
// The layout is read through IKeyboardLayout, so the rules run without a window in the CPU tests.

#include <cstdint>


namespace PhantomCore
{
class IKeyboardLayout
{
public:
    virtual ~IKeyboardLayout() = default;
    // The Virtual-Key the current layout gives a scan code with no modifier (MapVirtualKey MAPVK_VSC_TO_VK_EX, which
    // tells left and right Shift apart); 0 when the scan code has none. extended: the E0 prefix.
    [[nodiscard]] virtual std::uint16_t VirtualKeyOfScanCode(std::uint16_t scanCode, bool extended) const noexcept = 0;
};

// One RAWKEYBOARD report: VKey, MakeCode and whether RI_KEY_E0 is set.
struct RawKeyReport
{
    std::uint16_t virtualKey{};
    std::uint16_t scanCode{};
    bool extended{};
};

// The Virtual-Key InputState stores for report. Key presses and releases of one physical key always get the same
// value, whichever modifiers are held when each comes.
[[nodiscard]] std::uint16_t NormalizeRawKey(const RawKeyReport& report, const IKeyboardLayout& layout) noexcept;

} // namespace PhantomCore

#include "Input/Win32RawKeys.h"

#include <Windows.h>


namespace PhantomCore
{
namespace
{
    // The IME mode keys: Kana/Hangul, IME on, Junja, Final, Hanja/Kanji, IME off (VK_KANA..VK_IME_OFF).
    [[nodiscard]] bool IsImeModeKey(const std::uint16_t key) noexcept
    {
        return key >= VK_KANA && key <= VK_IME_OFF;
    }
} // namespace

std::uint16_t NormalizeRawKey(const RawKeyReport& report, const IKeyboardLayout& layout) noexcept
{
    if (report.virtualKey == VK_SHIFT)
        return layout.VirtualKeyOfScanCode(report.scanCode, false);
    if (report.virtualKey == VK_CONTROL)
        return report.extended ? VK_RCONTROL : VK_LCONTROL;
    if (report.virtualKey == VK_MENU)
        return report.extended ? VK_RMENU : VK_LMENU;
    // An E0 key the layout reports as an IME key (a Korean right Alt or Ctrl) is that IME key on that keyboard.
    if (!IsImeModeKey(report.virtualKey) || report.extended)
        return report.virtualKey;
    const std::uint16_t plain = layout.VirtualKeyOfScanCode(report.scanCode, false);
    const bool characterKey = plain != 0 && !IsImeModeKey(plain);
    return characterKey ? plain : report.virtualKey;
}

} // namespace PhantomCore

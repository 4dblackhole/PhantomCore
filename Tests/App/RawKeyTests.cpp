#include "RawKeyTests.h"
#include "PhantomCore.h"

#include <Windows.h>

#include <iostream>
#include <string_view>

using namespace PhantomCore;

namespace
{
    int failures = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failures;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    // A Korean layout's unmodified scan code mapping, as far as these checks need it.
    class FakeLayout final : public IKeyboardLayout
    {
    public:
        [[nodiscard]] std::uint16_t VirtualKeyOfScanCode(const std::uint16_t scanCode,
                                                         const bool extended) const noexcept override
        {
            switch (scanCode | (extended ? 0xE000U : 0U))
            {
            case 0x0D: return VK_OEM_PLUS;
            case 0x0C: return VK_OEM_MINUS;
            case 0x4E: return VK_ADD;
            case 0x2A: return VK_LSHIFT;
            case 0x36: return VK_RSHIFT;
            case 0x10: return 'Q';
            case 0xF2: return VK_HANGUL;
            case 0xF1: return VK_HANJA;
            case 0xE038: return VK_HANGUL;
            default: return 0;
            }
        }
    };

    [[nodiscard]] std::uint16_t Normalize(const std::uint16_t key, const std::uint16_t scan,
                                          const bool extended = false)
    {
        const FakeLayout layout;
        return NormalizeRawKey({key, scan, extended}, layout);
    }
}

int TestRawKeys()
{
    failures = 0;
    // The Korean layout reports Alt+= as VK_JUNJA; the game reads the = key it is, pressed and released alike.
    Check(Normalize(VK_JUNJA, 0x0D) == VK_OEM_PLUS, "Alt+= on the Korean layout is the = key.");
    for (std::uint16_t ime = VK_KANA; ime <= VK_IME_OFF; ++ime)
        Check(Normalize(ime, 0x0D) == VK_OEM_PLUS, "Any IME mode key reported for a character key is that key.");
    Check(Normalize(VK_OEM_PLUS, 0x0D) == VK_OEM_PLUS && Normalize(VK_OEM_MINUS, 0x0C) == VK_OEM_MINUS,
          "Character keys stay as reported.");
    Check(Normalize(VK_ADD, 0x4E) == VK_ADD && Normalize('Q', 0x10) == 'Q', "The numpad and letters stay too.");

    // Keys that are IME keys themselves stay: the Han/Eng and Hanja keys, and the right Alt on a Korean layout.
    Check(Normalize(VK_HANGUL, 0xF2) == VK_HANGUL && Normalize(VK_HANJA, 0xF1) == VK_HANJA,
          "The Han/Eng and Hanja keys stay.");
    Check(Normalize(VK_HANGUL, 0x38, true) == VK_HANGUL, "A Korean layout's right Alt stays the Han/Eng key.");
    Check(Normalize(VK_JUNJA, 0x7E) == VK_JUNJA, "An IME key on a scan code the layout has no key for stays.");

    // Modifiers are told apart as before.
    Check(Normalize(VK_SHIFT, 0x2A) == VK_LSHIFT && Normalize(VK_SHIFT, 0x36) == VK_RSHIFT, "Left and right Shift.");
    Check(Normalize(VK_CONTROL, 0x1D) == VK_LCONTROL && Normalize(VK_CONTROL, 0x1D, true) == VK_RCONTROL,
          "Left and right Ctrl.");
    Check(Normalize(VK_MENU, 0x38) == VK_LMENU && Normalize(VK_MENU, 0x38, true) == VK_RMENU, "Left and right Alt.");

    if (failures == 0)
        std::cout << "Raw Input keys: IME mode keys on character keys, modifiers.\n";
    return failures;
}

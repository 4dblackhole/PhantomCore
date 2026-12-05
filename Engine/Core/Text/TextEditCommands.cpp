#include "Text/TextEditCommands.h"

#include <array>


namespace PhantomCore
{
namespace
{
    // Win32 Virtual-Key values; this pure part does not include Windows.h.
    constexpr std::uint16_t KeyBack = 0x08;
    constexpr std::uint16_t KeyReturn = 0x0D;
    constexpr std::uint16_t KeyEscape = 0x1B;
    constexpr std::uint16_t KeyEnd = 0x23;
    constexpr std::uint16_t KeyHome = 0x24;
    constexpr std::uint16_t KeyLeft = 0x25;
    constexpr std::uint16_t KeyRight = 0x27;
    constexpr std::uint16_t KeyInsert = 0x2D;
    constexpr std::uint16_t KeyDelete = 0x2E;
    constexpr std::uint16_t KeyA = 'A';
    constexpr std::uint16_t KeyC = 'C';
    constexpr std::uint16_t KeyV = 'V';
    constexpr std::uint16_t KeyX = 'X';

    // Whether a modifier must be up, down, or does not matter.
    enum class Held : std::uint8_t
    {
        No,
        Yes,
        Either,
    };

    struct Binding
    {
        std::uint16_t virtualKey{};
        Held control{};
        Held shift{};
        TextEditOperation operation{};
    };

    [[nodiscard]] constexpr bool Matches(const Held held, const bool down) noexcept
    {
        return held == Held::Either || (held == Held::Yes) == down;
    }

    using Buffer = TextEditBuffer;
    // Home and End ignore Ctrl: a single line has one start and one end.
    constexpr std::array Bindings{
        Binding{KeyLeft, Held::No, Held::No, &Buffer::MoveLeft},
        Binding{KeyLeft, Held::No, Held::Yes, &Buffer::SelectLeft},
        Binding{KeyLeft, Held::Yes, Held::No, &Buffer::MoveWordLeft},
        Binding{KeyLeft, Held::Yes, Held::Yes, &Buffer::SelectWordLeft},
        Binding{KeyRight, Held::No, Held::No, &Buffer::MoveRight},
        Binding{KeyRight, Held::No, Held::Yes, &Buffer::SelectRight},
        Binding{KeyRight, Held::Yes, Held::No, &Buffer::MoveWordRight},
        Binding{KeyRight, Held::Yes, Held::Yes, &Buffer::SelectWordRight},
        Binding{KeyHome, Held::Either, Held::No, &Buffer::MoveHome},
        Binding{KeyHome, Held::Either, Held::Yes, &Buffer::SelectHome},
        Binding{KeyEnd, Held::Either, Held::No, &Buffer::MoveEnd},
        Binding{KeyEnd, Held::Either, Held::Yes, &Buffer::SelectEnd},
        Binding{KeyBack, Held::No, Held::Either, &Buffer::DeleteBackward},
        Binding{KeyBack, Held::Yes, Held::Either, &Buffer::DeleteWordBackward},
        Binding{KeyDelete, Held::No, Held::No, &Buffer::DeleteForward},
        Binding{KeyDelete, Held::No, Held::Yes, &Buffer::Cut},
        Binding{KeyDelete, Held::Yes, Held::Either, &Buffer::DeleteWordForward},
        Binding{KeyA, Held::Yes, Held::Either, &Buffer::SelectAll},
        Binding{KeyC, Held::Yes, Held::Either, &Buffer::Copy},
        Binding{KeyX, Held::Yes, Held::Either, &Buffer::Cut},
        Binding{KeyV, Held::Yes, Held::Either, &Buffer::PasteClipboard},
        Binding{KeyInsert, Held::Yes, Held::No, &Buffer::Copy},
        Binding{KeyInsert, Held::No, Held::Yes, &Buffer::PasteClipboard},
        Binding{KeyReturn, Held::Either, Held::Either, &Buffer::Submit},
        Binding{KeyEscape, Held::Either, Held::Either, &Buffer::Cancel}};
}

std::optional<TextEditOperation> FindTextEditOperation(const TextEditKey key) noexcept
{
    for (const Binding& binding : Bindings)
    {
        const bool modifiersMatch = Matches(binding.control, key.control) && Matches(binding.shift, key.shift);
        if (binding.virtualKey == key.virtualKey && modifiersMatch)
            return binding.operation;
    }
    return std::nullopt;
}

} // namespace PhantomCore

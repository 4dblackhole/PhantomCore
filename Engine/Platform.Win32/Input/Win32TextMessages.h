#pragma once

// Turns the window's keyboard, character and IME messages into TextInputEvents. The IMM32 and key-state reads go
// through ITextMessageSource, so the translation runs without a window in the CPU tests. Message, WPARAM and
// LPARAM values are the Win32 ones, passed as plain integers so this header needs no Windows.h.

#include "Input/Input.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>


namespace PhantomCore
{
class ITextMessageSource
{
public:
    virtual ~ITextMessageSource() = default;
    // GCS_RESULTSTR or GCS_COMPSTR of the current composition; empty when the IME cannot be read.
    [[nodiscard]] virtual std::optional<std::wstring> CompositionString(std::uint32_t kind) = 0;
    // GCS_CURSORPOS: the caret's UTF-16 index in the composition string.
    [[nodiscard]] virtual std::optional<std::size_t> CompositionCursor() = 0;
    // GCS_COMPATTR: one ATTR_* byte for each UTF-16 unit of the composition string.
    [[nodiscard]] virtual std::vector<std::uint8_t> CompositionAttributes() = 0;
    [[nodiscard]] virtual bool IsKeyDown(std::uint16_t virtualKey) const noexcept = 0;
};

class Win32TextMessageTranslator final
{
public:
    // Appends the events message stands for to events: none for a message that is not text input.
    void Translate(std::uint32_t message, std::uintptr_t wParam, std::intptr_t lParam, ITextMessageSource& source,
                   std::vector<TextInputEvent>& events);
    // Forgets a high surrogate still waiting for its pair.
    void Reset() noexcept;

private:
    static void TranslateKey(std::uint32_t message, std::uintptr_t wParam, const ITextMessageSource& source,
                             std::vector<TextInputEvent>& events);
    void TranslateCharacter(std::uintptr_t wParam, std::vector<TextInputEvent>& events);
    static void TranslateComposition(std::intptr_t lParam, ITextMessageSource& source,
                                     std::vector<TextInputEvent>& events);

    std::optional<wchar_t> pendingHighSurrogate_;
};

} // namespace PhantomCore

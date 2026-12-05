#include "Input/Win32TextMessages.h"

#include <Windows.h>

#include <algorithm>
#include <imm.h>
#include <tuple>
#include <utility>


namespace PhantomCore
{
namespace
{
    // The first code unit that is not a control character, and DEL.
    constexpr wchar_t FirstPrintableUnit = 0x20;
    constexpr wchar_t DeleteCharacter = 0x7F;
    constexpr char32_t SupplementaryBase = 0x10000;
    constexpr unsigned SurrogateShift = 10;
    constexpr wchar_t HighSurrogateFirst = 0xD800;
    constexpr wchar_t LowSurrogateFirst = 0xDC00;
    constexpr wchar_t SurrogateLast = 0xDFFF;

    [[nodiscard]] bool IsHighSurrogateUnit(const wchar_t unit) noexcept
    {
        return unit >= HighSurrogateFirst && unit < LowSurrogateFirst;
    }

    [[nodiscard]] bool IsLowSurrogateUnit(const wchar_t unit) noexcept
    {
        return unit >= LowSurrogateFirst && unit <= SurrogateLast;
    }

    [[nodiscard]] bool IsControlUnit(const wchar_t unit) noexcept
    {
        return unit < FirstPrintableUnit || unit == DeleteCharacter;
    }

    // The part being converted: the run of target attributes (ATTR_TARGET_CONVERTED / _NOTCONVERTED).
    [[nodiscard]] std::pair<std::size_t, std::size_t> TargetRange(const std::vector<std::uint8_t>& attributes,
                                                                   const std::size_t length) noexcept
    {
        const auto isTarget = [](const std::uint8_t attribute) {
            return attribute == ATTR_TARGET_CONVERTED || attribute == ATTR_TARGET_NOTCONVERTED;
        };
        const auto limit = attributes.begin() + static_cast<std::ptrdiff_t>(std::min(attributes.size(), length));
        const auto begin = std::find_if(attributes.begin(), limit, isTarget);
        const auto end = std::find_if_not(begin, limit, isTarget);
        return {static_cast<std::size_t>(begin - attributes.begin()), static_cast<std::size_t>(end - attributes.begin())};
    }
}

void Win32TextMessageTranslator::Translate(const std::uint32_t message, const std::uintptr_t wParam,
                                           const std::intptr_t lParam, ITextMessageSource& source,
                                           std::vector<TextInputEvent>& events)
{
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN)
        TranslateKey(message, wParam, source, events);
    else if (message == WM_CHAR)
        TranslateCharacter(wParam, events);
    else if (message == WM_IME_COMPOSITION)
        TranslateComposition(lParam, source, events);
    else if (message == WM_IME_ENDCOMPOSITION)
        events.push_back({TextInputEvent::CompositionEnd{}});
}

void Win32TextMessageTranslator::Reset() noexcept
{
    pendingHighSurrogate_.reset();
}

// A key the IME took arrives as VK_PROCESSKEY; editing with it would act on the key twice.
void Win32TextMessageTranslator::TranslateKey(const std::uint32_t message, const std::uintptr_t wParam,
                                              const ITextMessageSource& source,
                                              std::vector<TextInputEvent>& events)
{
    if (wParam == VK_PROCESSKEY)
        return;
    // AltGr arrives as Ctrl+Alt: with Alt down, Ctrl is not an editing modifier.
    const bool alt = message == WM_SYSKEYDOWN || source.IsKeyDown(VK_MENU);
    const bool control = source.IsKeyDown(VK_CONTROL) && !alt;
    events.push_back({TextInputEvent::EditKey{static_cast<std::uint16_t>(wParam), control, source.IsKeyDown(VK_SHIFT),
                                              alt}});
}

// Enter, Escape, Tab and Backspace come as edit keys; their control characters are dropped here.
void Win32TextMessageTranslator::TranslateCharacter(const std::uintptr_t wParam, std::vector<TextInputEvent>& events)
{
    const auto unit = static_cast<wchar_t>(wParam);
    const std::optional<wchar_t> high = std::exchange(pendingHighSurrogate_, std::nullopt);
    if (IsHighSurrogateUnit(unit))
    {
        pendingHighSurrogate_ = unit;
        return;
    }
    if (IsLowSurrogateUnit(unit))
    {
        if (!high.has_value())
            return;
        const char32_t codePoint = SupplementaryBase +
            ((static_cast<char32_t>(*high - HighSurrogateFirst) << SurrogateShift) |
             static_cast<char32_t>(unit - LowSurrogateFirst));
        events.push_back({TextInputEvent::Character{codePoint}});
        return;
    }
    if (IsControlUnit(unit))
        return;
    events.push_back({TextInputEvent::Character{static_cast<char32_t>(unit)}});
}

// One message can carry a finished result and the next composition: the result goes first.
void Win32TextMessageTranslator::TranslateComposition(const std::intptr_t lParam, ITextMessageSource& source,
                                                      std::vector<TextInputEvent>& events)
{
    if ((lParam & GCS_RESULTSTR) != 0)
    {
        if (auto result = source.CompositionString(GCS_RESULTSTR); result.has_value() && !result->empty())
            events.push_back({TextInputEvent::CompositionCommit{std::move(*result)}});
    }
    const bool hasComposition = (lParam & GCS_COMPSTR) != 0;
    // Without GCS_COMPSTR the composition is gone (a cancel, or the end of a commit).
    std::wstring text = hasComposition ? source.CompositionString(GCS_COMPSTR).value_or(std::wstring{}) : std::wstring{};
    if (!hasComposition && (lParam & GCS_RESULTSTR) != 0)
        return;
    TextInputEvent::CompositionUpdate update{};
    update.cursor = text.size();
    if ((lParam & GCS_CURSORPOS) != 0)
        update.cursor = std::min(source.CompositionCursor().value_or(text.size()), text.size());
    if ((lParam & GCS_COMPATTR) != 0)
        std::tie(update.targetBegin, update.targetEnd) = TargetRange(source.CompositionAttributes(), text.size());
    update.text = std::move(text);
    events.push_back({std::move(update)});
}

} // namespace PhantomCore

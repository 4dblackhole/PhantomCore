#include "TextMessageTests.h"
#include "PhantomCore.h"

#include <Windows.h>
#include <imm.h>

#include <iostream>
#include <map>
#include <string_view>
#include <variant>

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

    // A composition and key state set by the test instead of IMM32.
    class FakeSource final : public ITextMessageSource
    {
    public:
        std::map<std::uint32_t, std::wstring> strings;
        std::optional<std::size_t> cursor;
        std::vector<std::uint8_t> attributes;
        bool control{};
        bool shift{};
        bool alt{};

        std::optional<std::wstring> CompositionString(const std::uint32_t kind) override
        {
            const auto found = strings.find(kind);
            return found != strings.end() ? std::optional<std::wstring>{found->second} : std::nullopt;
        }
        std::optional<std::size_t> CompositionCursor() override
        {
            return cursor;
        }
        std::vector<std::uint8_t> CompositionAttributes() override
        {
            return attributes;
        }
        bool IsKeyDown(const std::uint16_t virtualKey) const noexcept override
        {
            if (virtualKey == VK_MENU)
                return alt;
            return (virtualKey == VK_CONTROL && control) || (virtualKey == VK_SHIFT && shift);
        }
    };

    [[nodiscard]] std::vector<TextInputEvent> Translate(Win32TextMessageTranslator& translator, FakeSource& source,
                                                        const UINT message, const WPARAM wParam, const LPARAM lParam)
    {
        std::vector<TextInputEvent> events;
        translator.Translate(message, static_cast<std::uintptr_t>(wParam), static_cast<std::intptr_t>(lParam), source,
                             events);
        return events;
    }
}

int TestTextMessages()
{
    failures = 0;
    Win32TextMessageTranslator translator;
    FakeSource source;

    Check(Translate(translator, source, WM_CHAR, 0xD83D, 0).empty(), "A high surrogate waits for its pair");
    const auto joined = Translate(translator, source, WM_CHAR, 0xDE00, 0);
    Check(joined.size() == 1 && std::get<TextInputEvent::Character>(joined[0].kind).codePoint == U'\U0001F600',
          "Two WM_CHAR halves make one character");
    Check(Translate(translator, source, WM_CHAR, 0xDE00, 0).empty(), "A lone low surrogate is dropped");
    Check(Translate(translator, source, WM_CHAR, 0x08, 0).empty() && Translate(translator, source, WM_CHAR, 0x7F, 0).empty() &&
              Translate(translator, source, WM_CHAR, 0x01, 0).empty(),
          "Backspace, Ctrl+Backspace and Ctrl+A characters are dropped (they come as edit keys)");
    const auto letter = Translate(translator, source, WM_CHAR, L'가', 0);
    Check(letter.size() == 1 && letter[0].Type() == TextInputEventType::Character, "A printable character passes");

    Check(Translate(translator, source, WM_KEYDOWN, VK_PROCESSKEY, 0).empty(), "A key the IME took is dropped");
    source.control = true;
    const auto key = Translate(translator, source, WM_KEYDOWN, VK_BACK, 0);
    const auto* edit = key.size() == 1 ? std::get_if<TextInputEvent::EditKey>(&key[0].kind) : nullptr;
    Check(edit != nullptr && edit->virtualKey == VK_BACK && edit->control && !edit->shift && !edit->alt,
          "A key-down carries its virtual key and modifiers");
    source.alt = true;
    const auto altGr = Translate(translator, source, WM_KEYDOWN, 'A', 0);
    const auto* altGrKey = altGr.size() == 1 ? std::get_if<TextInputEvent::EditKey>(&altGr[0].kind) : nullptr;
    Check(altGrKey != nullptr && !altGrKey->control && altGrKey->alt,
          "AltGr (Ctrl+Alt) is not a Ctrl editing key");
    source.alt = false;
    source.control = false;
    const auto system = Translate(translator, source, WM_SYSKEYDOWN, VK_LEFT, 0);
    Check(system.size() == 1 && std::get<TextInputEvent::EditKey>(system[0].kind).alt, "A system key is marked alt");

    source.strings = {{GCS_RESULTSTR, L"한"}, {GCS_COMPSTR, L"ㄱ"}};
    source.cursor = 1;
    source.attributes = {ATTR_INPUT};
    const auto both = Translate(translator, source, WM_IME_COMPOSITION, 0,
                                GCS_RESULTSTR | GCS_COMPSTR | GCS_CURSORPOS | GCS_COMPATTR);
    Check(both.size() == 2 && both[0].Type() == TextInputEventType::CompositionCommit &&
              std::get<TextInputEvent::CompositionCommit>(both[0].kind).text == L"한" &&
              both[1].Type() == TextInputEventType::CompositionUpdate,
          "A result and the next composition in one message come as a commit, then an update");
    if (both.size() == 2)
    {
        const auto& update = std::get<TextInputEvent::CompositionUpdate>(both[1].kind);
        Check(update.text == L"ㄱ" && update.cursor == 1 && update.targetBegin == update.targetEnd,
              "The update carries the composition and its cursor; Korean input has no target");
    }

    source.strings = {{GCS_COMPSTR, L"かんじ"}};
    source.cursor = 3;
    source.attributes = {ATTR_CONVERTED, ATTR_TARGET_CONVERTED, ATTR_TARGET_CONVERTED};
    const auto japanese = Translate(translator, source, WM_IME_COMPOSITION, 0, GCS_COMPSTR | GCS_CURSORPOS | GCS_COMPATTR);
    const auto* target = japanese.size() == 1 ? std::get_if<TextInputEvent::CompositionUpdate>(&japanese[0].kind) : nullptr;
    Check(target != nullptr && target->targetBegin == 1 && target->targetEnd == 3,
          "The part being converted is the run of target attributes");

    const auto resultOnly = Translate(translator, source, WM_IME_COMPOSITION, 0, GCS_RESULTSTR);
    Check(resultOnly.empty(), "A result the IME cannot give adds nothing");
    source.strings = {{GCS_RESULTSTR, L"漢字"}};
    const auto committed = Translate(translator, source, WM_IME_COMPOSITION, 0, GCS_RESULTSTR);
    Check(committed.size() == 1 && committed[0].Type() == TextInputEventType::CompositionCommit,
          "A result without a composition is only a commit");
    const auto cancelled = Translate(translator, source, WM_IME_COMPOSITION, 0, 0);
    Check(cancelled.size() == 1 && std::get<TextInputEvent::CompositionUpdate>(cancelled[0].kind).text.empty(),
          "A composition message without strings empties the composition");
    const auto ended = Translate(translator, source, WM_IME_ENDCOMPOSITION, 0, 0);
    Check(ended.size() == 1 && ended[0].Type() == TextInputEventType::CompositionEnd, "The end of a composition passes");
    Check(Translate(translator, source, WM_MOUSEMOVE, 0, 0).empty(), "Other messages are not text input");
    if (failures == 0)
        std::cout << "Win32 text messages: surrogates, edit keys, IME results, targets and cancels passed.\n";
    return failures;
}

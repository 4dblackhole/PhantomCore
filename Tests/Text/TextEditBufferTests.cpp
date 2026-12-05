#include "TextEditTests.h"
#include "PhantomCore.h"

#include <iostream>
#include <optional>
#include <string>
#include <string_view>

using namespace PhantomCore;

namespace
{
    int failures = 0;

    // Win32 Virtual-Key values the key table uses.
    constexpr std::uint16_t KeyBack = 0x08;
    constexpr std::uint16_t KeyTab = 0x09;
    constexpr std::uint16_t KeyReturn = 0x0D;
    constexpr std::uint16_t KeyEscape = 0x1B;
    constexpr std::uint16_t KeyHome = 0x24;
    constexpr std::uint16_t KeyLeft = 0x25;
    constexpr std::uint16_t KeyInsert = 0x2D;
    constexpr std::uint16_t KeyDelete = 0x2E;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failures;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    [[nodiscard]] TextEditResult Run(TextEditBuffer& buffer, const TextEditKey key, const TextEditContext& context = {})
    {
        const std::optional<TextEditOperation> operation = FindTextEditOperation(key);
        return operation.has_value() ? (buffer.*(*operation))(context) : TextEditResult{};
    }

    [[nodiscard]] TextEditBuffer WithText(const std::wstring_view text, TextFieldRules rules = {})
    {
        TextEditBuffer buffer(std::move(rules));
        buffer.SetText(text);
        return buffer;
    }

    void TestKeyTable()
    {
        Check(FindTextEditOperation({KeyLeft, false, true}) == &TextEditBuffer::SelectLeft &&
                  FindTextEditOperation({KeyLeft, true, false}) == &TextEditBuffer::MoveWordLeft,
              "Shift and Ctrl pick the arrow commands");
        Check(FindTextEditOperation({KeyHome, true, true}) == &TextEditBuffer::SelectHome,
              "Ctrl does not change Home on one line");
        Check(FindTextEditOperation({KeyBack, false, true}) == &TextEditBuffer::DeleteBackward &&
                  FindTextEditOperation({KeyBack, true, false}) == &TextEditBuffer::DeleteWordBackward,
              "Backspace ignores Shift; Ctrl deletes a word");
        Check(FindTextEditOperation({KeyDelete, false, true}) == &TextEditBuffer::Cut &&
                  FindTextEditOperation({KeyInsert, true, false}) == &TextEditBuffer::Copy &&
                  FindTextEditOperation({KeyInsert, false, true}) == &TextEditBuffer::PasteClipboard,
              "Shift+Delete, Ctrl+Insert and Shift+Insert are the old clipboard keys");
        Check(FindTextEditOperation({'A', true, false}) == &TextEditBuffer::SelectAll &&
                  FindTextEditOperation({KeyReturn, false, false}) == &TextEditBuffer::Submit &&
                  FindTextEditOperation({KeyEscape, false, false}) == &TextEditBuffer::Cancel,
              "Ctrl+A, Enter and Escape have their commands");
        Check(!FindTextEditOperation({KeyTab, false, false}).has_value() &&
                  !FindTextEditOperation({'A', false, false}).has_value(),
              "Tab and plain letters are not commands");
    }

    // #1: an IME Backspace (VK_PROCESSKEY, never an edit key) only shrinks the composition.
    void TestCompositionBackspace()
    {
        TextEditBuffer buffer = WithText(L"ab");
        for (const std::wstring_view step : {L"ㅎ", L"하", L"한", L"하", L"ㅎ"})
            static_cast<void>(buffer.UpdateComposition({std::wstring(step), step.size()}));
        Check(buffer.Text() == L"ab" && buffer.Composition() && buffer.Composition()->text == L"ㅎ",
              "Composing and its IME backspaces leave the committed text alone");
        std::wstring shown;
        buffer.BuildShownText(shown);
        Check(shown == L"abㅎ" && buffer.ShownCaret() == 3, "The composition shows at the caret");
        const TextEditResult ended = buffer.UpdateComposition({});
        Check(!buffer.Composition() && !ended.textChanged && buffer.Text() == L"ab",
              "An empty composition ends it without changing the text");
        const TextEditResult erased = Run(buffer, {KeyBack, false, false});
        Check(erased.textChanged && buffer.Text() == L"a", "The next Backspace deletes one committed character");
    }

    // #5, #6, #12: selections and what replaces them.
    void TestSelectionReplacement()
    {
        TextEditBuffer all = WithText(L"hello");
        static_cast<void>(Run(all, {'A', true, false}));
        const TextEditResult typed = all.InsertCharacter(U'a');
        Check(typed.textChanged && all.Text() == L"a" && all.Caret() == 1 && !all.HasSelection(),
              "Typing over a whole selection replaces it");

        TextEditBuffer composing = WithText(L"hello");
        static_cast<void>(Run(composing, {'A', true, false}));
        const TextEditResult started = composing.UpdateComposition({L"ㅎ", 1});
        Check(started.textChanged && composing.Text().empty() && composing.Composition().has_value(),
              "Starting a composition deletes the selection first");
        static_cast<void>(composing.UpdateComposition({}));
        static_cast<void>(composing.CancelComposition());
        Check(composing.Text().empty() && !composing.Composition(), "Cancelling the composition keeps the deletion");

        TextEditBuffer home = WithText(L"hello");
        static_cast<void>(Run(home, {KeyHome, false, true}));
        Check(home.SelectionStart() == 0 && home.SelectionEnd() == 5, "Shift+Home selects to the start");
        static_cast<void>(home.InsertCharacter(U'x'));
        Check(home.Text() == L"x", "Typing replaces the Shift+Home selection");

        TextEditBuffer collapse = WithText(L"hello");
        static_cast<void>(Run(collapse, {KeyLeft, false, true}));
        Check(collapse.SelectionStart() == 4 && collapse.SelectionEnd() == 5, "Shift+Left selects one character");
        static_cast<void>(Run(collapse, {KeyLeft, false, false}));
        Check(collapse.Caret() == 4 && !collapse.HasSelection(), "Left collapses a selection to its left end");
    }

    // #7 to #10: what pasting and committing may put in a field.
    void TestRules()
    {
        TextEditBuffer lines;
        static_cast<void>(lines.Paste(L"ab\r\ncd\n\te"));
        Check(lines.Text() == L"abcde", "Pasting drops line breaks and tabs without adding spaces");

        TextFieldRules digits;
        digits.allowedCharacters = U"0123456789";
        TextEditBuffer number = WithText(L"12", digits);
        const TextEditResult refused = number.Paste(L"3a4");
        Check(!refused.textChanged && number.Text() == L"12", "A paste with a disallowed character is refused whole");
        Check(!number.InsertCharacter(U'x').textChanged && number.InsertCharacter(U'3').textChanged &&
                  number.Text() == L"123",
              "A number field takes digits only");

        TextFieldRules five;
        five.maxLength = 5;
        TextEditBuffer cut = WithText(L"abc", five);
        static_cast<void>(cut.Paste(L"defgh"));
        Check(cut.Text() == L"abcde", "A paste is cut at maxLength");
        TextEditBuffer pair = WithText(L"abcd", five);
        static_cast<void>(pair.Paste(L"x\U0001F600"));
        Check(pair.Text() == L"abcdx", "A cut at maxLength drops a whole surrogate pair");
        TextEditBuffer pairOnly = WithText(L"abcd", five);
        Check(!pairOnly.Paste(L"\U0001F600").textChanged && pairOnly.Text() == L"abcd",
              "A pair that does not fit is not pasted at all");

        TextEditBuffer full = WithText(L"abcde", five);
        static_cast<void>(full.UpdateComposition({L"한", 1}));
        const TextEditResult committed = full.CommitComposition(L"한");
        Check(!committed.textChanged && full.Text() == L"abcde" && !full.Composition(),
              "A commit into a full field disappears");
        Check(!full.InsertCharacter(U'z').textChanged, "A full field refuses a typed character");

        TextEditBuffer nearlyFull = WithText(L"abcd", five);
        static_cast<void>(nearlyFull.UpdateComposition({L"한글", 2}));
        std::wstring shownNearlyFull;
        nearlyFull.BuildShownText(shownNearlyFull);
        Check(shownNearlyFull == L"abcd한" && nearlyFull.ShownCaret() == 5,
              "A composition shows only what fits maxLength with the committed text");
        TextEditBuffer fullComposing = WithText(L"abcde", five);
        Check(!fullComposing.UpdateComposition({L"한", 1}).textChanged && !fullComposing.Composition(),
              "A full field shows no composition");
        TextEditBuffer trimmed = WithText(L"a\tb\nc");
        Check(trimmed.Text() == L"abc", "SetText drops control characters");
        trimmed.SetRules(TextFieldRules{2, std::nullopt});
        Check(trimmed.Text() == L"ab" && trimmed.Caret() == 2, "Shorter rules cut the text");
    }

    // #11, #14: word and surrogate-pair movement and deletion.
    void TestMovement()
    {
        TextEditBuffer words = WithText(L"hello world");
        static_cast<void>(Run(words, {KeyBack, true, false}));
        Check(words.Text() == L"hello ", "Ctrl+Backspace deletes the word before the caret");
        TextEditBuffer forward = WithText(L"hello world");
        static_cast<void>(forward.PlaceCaret(0, false));
        static_cast<void>(Run(forward, {KeyDelete, true, false}));
        Check(forward.Text() == L" world", "Ctrl+Delete deletes the word after the caret");
        TextEditBuffer korean = WithText(L"가나, 다라");
        static_cast<void>(korean.PlaceCaret(0, false));
        std::wstring stops;
        for (int step = 0; step < 3; ++step)
        {
            static_cast<void>(Run(korean, {0x27, true, false}));
            stops += std::to_wstring(korean.Caret());
        }
        Check(stops == L"236", "Ctrl+Right walks Hangul words and punctuation");

        TextEditBuffer emoji = WithText(L"a\U0001F600b");
        static_cast<void>(emoji.PlaceCaret(3, false));
        static_cast<void>(Run(emoji, {KeyLeft, false, false}));
        Check(emoji.Caret() == 1, "Left steps over a surrogate pair");
        static_cast<void>(emoji.PlaceCaret(2, false));
        Check(emoji.Caret() == 1, "A caret placed inside a pair moves to its start");
        static_cast<void>(emoji.PlaceCaret(4, false));
        Check(emoji.Caret() == 4, "A caret placed at the end stays there");
        static_cast<void>(emoji.PlaceCaret(3, false));
        static_cast<void>(Run(emoji, {KeyBack, false, false}));
        Check(emoji.Text() == L"ab" && emoji.Caret() == 1, "Backspace deletes a whole surrogate pair");
    }

    // #13: the clipboard goes through the context and the result only.
    void TestClipboard()
    {
        TextEditBuffer buffer = WithText(L"hello");
        const TextEditResult copiedNothing = Run(buffer, {'C', true, false});
        const TextEditResult cutNothing = Run(buffer, {'X', true, false});
        Check(!copiedNothing.clipboardWrite && !cutNothing.clipboardWrite && buffer.Text() == L"hello",
              "Copy and cut without a selection write nothing");
        static_cast<void>(buffer.Select(1, 4));
        const TextEditResult copied = Run(buffer, {'C', true, false});
        Check(copied.clipboardWrite == std::optional<std::wstring>{L"ell"} && buffer.Text() == L"hello",
              "Copy writes the selection once");
        const TextEditResult cut = Run(buffer, {'X', true, false});
        Check(cut.clipboardWrite == std::optional<std::wstring>{L"ell"} && buffer.Text() == L"ho",
              "Cut writes and deletes the selection");
        TextEditContext failing;
        failing.readClipboard = []() -> std::optional<std::wstring> { return std::nullopt; };
        const TextEditResult pasted = Run(buffer, {'V', true, false}, failing);
        Check(!pasted.textChanged && buffer.Text() == L"ho", "A clipboard that cannot be read changes nothing");
        TextEditContext reading;
        reading.readClipboard = []() -> std::optional<std::wstring> { return L"ey\r\n"; };
        static_cast<void>(Run(buffer, {'V', true, false}, reading));
        Check(buffer.Text() == L"heyo", "Ctrl+V pastes the clipboard's text at the caret");
        Check(Run(buffer, {KeyReturn, false, false}).submitted && Run(buffer, {KeyEscape, false, false}).canceled,
              "Enter submits and Escape cancels");
    }
}

int TestTextEditBuffer()
{
    failures = 0;
    TestKeyTable();
    TestCompositionBackspace();
    TestSelectionReplacement();
    TestRules();
    TestMovement();
    TestClipboard();
    if (failures == 0)
        std::cout << "Text edit buffer: keys, composition, selection, rules, words, pairs and clipboard passed.\n";
    return failures;
}

#include "Visual2DTextFieldTests.h"
#include "PhantomCore.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    int failures = 0;
    // Logical units each code point of a fake measurement is wide.
    constexpr float GlyphWidth = 10.0F;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failures;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    // Records what a text field asks of the window.
    class FakeHost final : public ITextInputHost
    {
    public:
        int activations{};
        int deactivations{};
        int cancels{};
        std::optional<TextInputArea> area;
        std::optional<std::wstring> clipboard;
        std::vector<std::wstring> writes;

        void Activate() noexcept override
        {
            ++activations;
        }
        void Deactivate() noexcept override
        {
            ++deactivations;
        }
        void CancelComposition() noexcept override
        {
            ++cancels;
        }
        void SetCompositionArea(const TextInputArea caret) noexcept override
        {
            area = caret;
        }
        std::optional<std::wstring> ReadClipboardText() override
        {
            return clipboard;
        }
        bool WriteClipboardText(const std::wstring_view text) noexcept override
        {
            writes.emplace_back(text);
            return true;
        }
        std::optional<double> CaretBlinkSeconds() const noexcept override
        {
            return 0.5;
        }
        DoubleClickSettings DoubleClick() const noexcept override
        {
            return {};
        }
    };

    // One Scene's input: a pointer router, a keyboard router and the fake window.
    struct Screen
    {
        // The host first: the keyboard router borrows it while a field has the focus, so the router goes first.
        FakeHost host;
        Visual2DCanvas canvas;
        Visual2DInputRouter pointer;
        Visual2DKeyboardRouter keyboard;
        std::vector<Action> actions;

        // Plays the renderer: every text that asks for caret stops gets one per code point.
        void Measure()
        {
            for (const DrawPacket& packet : canvas.BuildDrawList())
            {
                const auto* text = std::get_if<TextPacket>(&packet.content);
                if (text == nullptr || !text->measurement || !text->measurement->caretStopsRequested)
                    continue;
                const std::wstring_view value = text->text->value;
                text->measurement->caretStops.clear();
                float x = 0.0F;
                for (std::size_t index = 0; index < value.size(); index = NextCodePointBoundary(value, index))
                {
                    text->measurement->caretStops.push_back({index, x});
                    x += GlyphWidth;
                }
                text->measurement->caretStops.push_back({value.size(), x});
            }
            canvas.Update(0.0);
        }

        KeyboardResult Keys(const std::vector<TextInputEvent>& events = {})
        {
            const KeyboardCanvas entry{&canvas, &pointer, {}};
            const KeyboardResult result = keyboard.Process({&entry, 1}, {events, &host});
            Collect();
            return result;
        }

        // A press and release at point, as one Update each, with keyboard routing after the press.
        void Click(const Point point)
        {
            pointer.Process(canvas, {point, true, true, true, false});
            static_cast<void>(Keys());
            pointer.Process(canvas, {point, true, false, false, true});
            static_cast<void>(Keys());
        }

        void Collect()
        {
            for (Action& action : canvas.TakeActions())
                actions.push_back(action);
        }

        [[nodiscard]] std::size_t Count(const ActionType type) const
        {
            return static_cast<std::size_t>(
                std::ranges::count_if(actions, [type](const Action& action) { return action.Type() == type; }));
        }
    };

    [[nodiscard]] Point Center(const Visual2DNode& node)
    {
        const Rect bounds = node.BoundsInCanvas();
        return {bounds.x + bounds.width * 0.5F, bounds.y + bounds.height * 0.5F};
    }

    // The canvas point over the caret stop index of field (padding 10 by default).
    [[nodiscard]] Point AtIndex(const Visual2DNode& field, const std::size_t index)
    {
        const Rect bounds = field.BoundsInCanvas();
        return {bounds.x + TextFieldStyle{}.horizontalPadding + GlyphWidth * static_cast<float>(index),
                bounds.y + bounds.height * 0.5F};
    }

    [[nodiscard]] TextInputEvent Key(const std::uint16_t key, const bool control = false, const bool shift = false)
    {
        return {TextInputEvent::EditKey{key, control, shift, false}};
    }

    [[nodiscard]] TextInputEvent Char(const char32_t character)
    {
        return {TextInputEvent::Character{character}};
    }

    [[nodiscard]] TextInputEvent Compose(std::wstring text)
    {
        const std::size_t cursor = text.size();
        return {TextInputEvent::CompositionUpdate{std::move(text), cursor, 0, 0}};
    }

    [[nodiscard]] TextFieldComponent& FieldOf(Visual2DNode& node)
    {
        return *node.GetComponent<TextFieldComponent>();
    }

    // #1, #2, #5: typing, the IME and losing the focus to a click elsewhere.
    void TestTypingAndBlur()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
        TextFieldComponent& field = FieldOf(node);
        screen.Click(Center(node));
        Check(field.HasKeyboardFocus() && screen.host.activations == 1, "A click focuses the field and attaches the IME");
        static_cast<void>(screen.Keys({Char(U'a'), Char(U'b')}));
        Check(field.Text() == L"ab" && screen.Count(ActionType::TextChanged) == 2, "Typed characters change the text");
        Check(!field.IsCaretShown(), "The caret hides until the renderer measured the new text");
        screen.Measure();
        Check(field.IsCaretShown(), "The caret shows once the stops match the text");

        screen.actions.clear();
        static_cast<void>(screen.Keys({Compose(L"ㅎ"), Compose(L"하"), Compose(L"한"), Key(VK_PROCESSKEY)}));
        Check(field.Text() == L"ab" && field.IsComposing() && screen.Count(ActionType::TextChanged) == 0,
              "Composing changes no committed text");
        static_cast<void>(screen.Keys({Compose(L"하"), Compose(L"ㅎ"), Compose(L""), {TextInputEvent::CompositionEnd{}}}));
        Check(!field.IsComposing() && field.Text() == L"ab", "IME backspaces end the composition without a change");
        static_cast<void>(screen.Keys({Key(VK_BACK)}));
        Check(field.Text() == L"a" && screen.Count(ActionType::TextChanged) == 1,
              "The next Backspace deletes one committed character");

        static_cast<void>(screen.Keys({Char(U'b'), Compose(L"한")}));
        screen.actions.clear();
        const int deactivations = screen.host.deactivations;
        screen.Click({-600, -300});
        Check(field.Text() == L"ab한" && !field.HasKeyboardFocus(), "A click elsewhere commits the composition and blurs");
        Check(screen.Count(ActionType::TextChanged) == 1 && screen.host.deactivations == deactivations + 1,
              "The blur reports one change and detaches the IME once");

        screen.Click(Center(node));
        static_cast<void>(screen.Keys({Key('A', true), Char(U'z')}));
        Check(field.Text() == L"z" && field.Caret() == 1, "Ctrl+A and a character replace the whole text");
    }

    // #3: a click on another field while composing.
    // The focused frame takes the focused image as well as the focused colour.
    void TestFocusedFrame()
    {
        Screen screen;
        TextFieldStyle style;
        style.frame.focusedImage = ImageHandle{7};
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40}, style, {}, "Framed");
        const auto& frame = *node.GetComponent<SpriteVisualComponent>();
        Check(frame.Style().normalImage.value == 0, "An unfocused field shows the normal frame");
        screen.Click(Center(node));
        Check(FieldOf(node).HasKeyboardFocus() && frame.Style().normalImage.value == 7, "A focused field shows the focused image");
    }

    void TestFocusMove()
    {
        Screen screen;
        Visual2DNode& first = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40}, {}, {}, "First");
        Visual2DNode& second = CreateTextField(screen.canvas.Root(), {100, 200, 300, 40}, {}, {}, "Second");
        screen.Click(Center(first));
        static_cast<void>(screen.Keys({Compose(L"한")}));
        screen.Click(Center(second));
        Check(FieldOf(first).Text() == L"한" && !FieldOf(first).IsComposing(), "The field left behind commits");
        Check(FieldOf(second).HasKeyboardFocus() && !FieldOf(second).IsComposing(), "The clicked field has the focus");
        Check(screen.host.activations == 1 && screen.host.deactivations == 0 && screen.host.cancels >= 1,
              "The IME stays attached and its own composition is cancelled");
        const auto focusChanges = std::ranges::count_if(screen.actions, [](const Action& action) {
            return action.FocusGained().has_value();
        });
        Check(focusChanges == 3, "Focus changes: gained, lost, gained");
    }

    // #4 and a hidden node: the composition has nowhere to go.
    void TestRemovedAndHidden()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
        screen.Click(Center(node));
        static_cast<void>(screen.Keys({Char(U'a'), Compose(L"한")}));
        Check(screen.canvas.RemoveNode(node.Id()), "The field can be removed");
        const KeyboardResult afterRemoval = screen.Keys({Char(U'x')});
        Check(!screen.keyboard.HasFocus() && screen.host.deactivations == 1 && !afterRemoval.captured,
              "Removing the focused node drops the focus and detaches the IME once");

        Visual2DNode& hidden = CreateTextField(screen.canvas.Root(), {100, 200, 300, 40});
        screen.Click(Center(hidden));
        static_cast<void>(screen.Keys({Char(U'a'), Compose(L"한")}));
        hidden.SetVisible(false);
        static_cast<void>(screen.Keys());
        Check(!screen.keyboard.HasFocus() && FieldOf(hidden).Text() == L"a" && !FieldOf(hidden).IsComposing(),
              "Hiding the focused node drops its composition");
        Check(!screen.keyboard.Focus(screen.canvas, hidden.Id(), &screen.host), "A hidden field cannot take the focus");
    }

    // #6, #16: Escape after an IME cancel; the Scene's shortcuts wait one Update.
    void TestEscape()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
        TextFieldComponent& field = FieldOf(node);
        field.SetText(L"hello");
        static_cast<void>(screen.keyboard.Focus(screen.canvas, node.Id(), &screen.host));
        field.SelectAll();
        static_cast<void>(screen.Keys({Compose(L"ㅎ")}));
        Check(field.Text().empty(), "A composition replaces the selection");
        const KeyboardResult escaped =
            screen.Keys({Compose(L""), {TextInputEvent::CompositionEnd{}}, Key(VK_ESCAPE)});
        Check(escaped.captured && !field.HasKeyboardFocus() && field.Text().empty() && !field.IsComposing(),
              "Escape after the IME's cancel leaves the field, which keeps the deleted selection");
        Check(screen.Count(ActionType::TextCanceled) == 1, "Escape reports TextCanceled");
        Check(!screen.Keys({Key(VK_ESCAPE)}).captured, "The next Escape belongs to the Scene");

        static_cast<void>(screen.keyboard.Focus(screen.canvas, node.Id(), &screen.host));
        static_cast<void>(screen.Keys({Key(VK_RETURN)}));
        Check(screen.Count(ActionType::TextSubmitted) == 1 && field.HasKeyboardFocus(),
              "Enter submits and keeps the focus");
        static_cast<void>(screen.Keys({Key(VK_TAB)}));
        Check(field.HasKeyboardFocus(), "Tab does nothing");
    }

    // #13: the clipboard through the host.
    void TestClipboard()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
        TextFieldComponent& field = FieldOf(node);
        field.SetText(L"hello");
        static_cast<void>(screen.keyboard.Focus(screen.canvas, node.Id(), &screen.host));
        static_cast<void>(screen.Keys({Key('C', true)}));
        Check(screen.host.writes.empty(), "Copy without a selection writes nothing");
        static_cast<void>(screen.Keys({Key('A', true), Key('C', true)}));
        Check(screen.host.writes == std::vector<std::wstring>{L"hello"}, "Copy writes the selection once");
        screen.host.clipboard.reset();
        static_cast<void>(screen.Keys({Key(VK_END), Key('V', true)}));
        Check(field.Text() == L"hello", "A clipboard that cannot be read changes nothing");
        screen.host.clipboard = L" world\r\n";
        static_cast<void>(screen.Keys({Key('V', true)}));
        Check(field.Text() == L"hello world", "Ctrl+V pastes the host's clipboard");
    }

    // #15: double click selects a word; a drag past the edge selects to the end and scrolls.
    void TestMouse()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 60, 40});
        TextFieldComponent& field = FieldOf(node);
        field.SetText(L"foo bar");
        screen.Measure();
        screen.Click(AtIndex(node, 4));
        screen.canvas.Update(0.05);
        screen.Click(AtIndex(node, 4));
        Check(field.SelectionStart() == 4 && field.SelectionEnd() == 7, "A double click selects the word under it");

        screen.canvas.Update(1.0);
        static_cast<void>(screen.Keys({Key(VK_HOME)}));
        const Point start = AtIndex(node, 0);
        screen.pointer.Process(screen.canvas, {start, true, true, true, false});
        static_cast<void>(screen.Keys());
        Check(field.Caret() == 0 && field.SelectionEnd() == 0, "A press puts the caret at the nearest stop");
        screen.pointer.Process(screen.canvas, {{start.x + 400, start.y}, true, true, false, false});
        screen.canvas.Update(0.0);
        Check(field.SelectionStart() == 0 && field.SelectionEnd() == 7, "A drag past the edge selects to the end");
        const auto packets = screen.canvas.BuildDrawList();
        const auto text = std::ranges::find_if(packets, [](const DrawPacket& packet) {
            const auto* drawn = std::get_if<TextPacket>(&packet.content);
            return drawn != nullptr && drawn->text->value == L"foo bar";
        });
        // 7 glyphs are 70 wide; the 40-wide view keeps the 2-wide caret inside: 70 - 38.
        Check(text != packets.end() && std::get<TextPacket>(text->content).textOffset.x == -32.0F,
              "The text scrolls left to keep the caret in view");
    }

    // #19 and the IME window position.
    void TestWindowAndIme()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
        TextFieldComponent& field = FieldOf(node);
        screen.Click(Center(node));
        static_cast<void>(screen.Keys({Char(U'a')}));
        screen.Measure();
        static_cast<void>(screen.Keys());
        Check(screen.host.area.has_value() && screen.host.area->height > 0, "The IME learns where the caret is");
        static_cast<void>(screen.Keys({Compose(L"한"), {TextInputEvent::WindowDeactivated{}}}));
        Check(field.Text() == L"a한" && !field.IsComposing() && field.HasKeyboardFocus(),
              "Leaving the window commits the composition and keeps the focus");
        screen.Measure();
        Check(!field.IsCaretShown(), "The caret hides while the window is behind");
        static_cast<void>(screen.Keys({{TextInputEvent::WindowActivated{}}}));
        screen.canvas.Update(0.0);
        Check(field.IsCaretShown(), "The caret returns with the window");
        screen.keyboard.Blur();
        Check(!field.HasKeyboardFocus() && screen.host.deactivations == 1, "Blur gives the focus up");
    }

    [[nodiscard]] TextInputEvent Commit(std::wstring text)
    {
        return {TextInputEvent::CompositionCommit{std::move(text)}};
    }

    // A result the IME sends after the field committed its own copy goes in once, on each of the four paths.
    void TestLateCommits()
    {
        {
            Screen screen;
            Visual2DNode& first = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40}, {}, {}, "First");
            Visual2DNode& second = CreateTextField(screen.canvas.Root(), {100, 200, 300, 40}, {}, {}, "Second");
            screen.Click(Center(first));
            static_cast<void>(screen.Keys({Compose(L"한")}));
            screen.Click(Center(second));
            static_cast<void>(screen.Keys({Commit(L"한")}));
            Check(FieldOf(first).Text() == L"한" && FieldOf(second).Text().empty(),
                  "A late result after a focus move goes nowhere");
        }
        {
            Screen screen;
            Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
            screen.Click(Center(node));
            static_cast<void>(screen.Keys({Char(U'a'), Compose(L"한")}));
            screen.Click(Center(node));
            static_cast<void>(screen.Keys({Commit(L"한")}));
            Check(FieldOf(node).Text() == L"a한", "A late result after a click in the field goes in once");
        }
        {
            Screen screen;
            Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
            screen.Click(Center(node));
            static_cast<void>(screen.Keys({Char(U'a'), Compose(L"한")}));
            static_cast<void>(screen.Keys({Key(VK_LEFT), Commit(L"한")}));
            Check(FieldOf(node).Text() == L"a한", "A late result after an editing key goes in once");
            static_cast<void>(screen.Keys({Compose(L"가"), Commit(L"가")}));
            Check(FieldOf(node).Text() == L"a가한", "The next composition's result goes in again");
        }
        {
            Screen screen;
            Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
            screen.Click(Center(node));
            static_cast<void>(screen.Keys({Char(U'a'), Compose(L"한"), {TextInputEvent::WindowDeactivated{}}}));
            static_cast<void>(screen.Keys({Commit(L"한")}));
            Check(FieldOf(node).Text() == L"a한", "A late result after the window left the front goes in once");
        }
    }

    // AltGr characters are not Ctrl commands; function keys stay the Scene's while a field has the focus.
    void TestKeysAndClusters()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
        TextFieldComponent& field = FieldOf(node);
        field.SetText(L"abc");
        screen.Click(Center(node));
        const KeyboardResult keys = screen.Keys({TextInputEvent{TextInputEvent::EditKey{'A', false, false, true}}});
        Check(field.SelectionStart() == field.SelectionEnd(), "AltGr+A selects nothing");
        Check(keys.Captures(VK_ESCAPE) && keys.Captures('A') && !keys.Captures(VK_F1) && !keys.Captures(VK_F24),
              "A focused field takes keys but leaves F1-F24 to the Scene");
        Check(!KeyboardResult{}.Captures(VK_ESCAPE), "Without a focused field no key is taken");

        // e + combining acute is one cluster; before the renderer measured the text the caret moved by code point.
        field.SetText(L"e\u0301x");
        static_cast<void>(screen.Keys({Key(VK_LEFT), Key(VK_LEFT)}));
        Check(field.Caret() == 1, "Without stops the caret moves by code point");
        for (const DrawPacket& packet : screen.canvas.BuildDrawList())
        {
            const auto* text = std::get_if<TextPacket>(&packet.content);
            if (text != nullptr && text->measurement && text->measurement->caretStopsRequested)
                text->measurement->caretStops = {{0, 0.0F}, {2, 10.0F}, {3, 20.0F}};
        }
        screen.canvas.Update(0.0);
        Check(field.Caret() == 0, "Once the stops are known a caret inside a cluster moves to its start");
    }

    void TestNumberFieldAndFonts()
    {
        Screen screen;
        TextFieldRules digits;
        digits.allowedCharacters = U"0123456789";
        TextFieldStyle style;
        style.text.fonts = {TextFont{TextFontSource::System, L"Latin", {}},
                            {{0xAC00, 0xD7A3, TextFont{TextFontSource::System, L"Korean", {}}}}};
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40}, style, digits);
        TextFieldComponent& field = FieldOf(node);
        field.SetText(L"12");
        static_cast<void>(screen.keyboard.Focus(screen.canvas, node.Id(), &screen.host));
        screen.host.clipboard = L"3a4";
        static_cast<void>(screen.Keys({Key('V', true), Char(U'x'), Char(U'3')}));
        Check(field.Text() == L"123", "A number field refuses a mixed paste whole and takes digits");

        Visual2DNode& named = CreateTextField(screen.canvas.Root(), {100, 200, 300, 40}, style);
        FieldOf(named).SetText(L"abc");
        const auto fontOf = [&screen](const std::wstring_view value) -> std::wstring {
            for (const DrawPacket& packet : screen.canvas.BuildDrawList())
            {
                const auto* text = std::get_if<TextPacket>(&packet.content);
                if (text != nullptr && text->text->value == value)
                    return text->text->font.value;
            }
            return {};
        };
        Check(fontOf(L"abc") == L"Latin", "The font choice picks the font of the text");
        FieldOf(named).SetText(L"abc한");
        Check(fontOf(L"abc한") == L"Korean", "Hangul in the text switches the font");
    }

    // A search box: the caret stays at the end and the screen keys stay the Scene's, except while the IME composes.
    void TestSearchBox()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {100, 300, 300, 40});
        TextFieldComponent& field = FieldOf(node);
        field.SetPlaceholder(L"search");
        field.SetSearchBox(true);
        const auto shows = [&screen](const std::wstring_view value) {
            return std::ranges::any_of(screen.canvas.BuildDrawList(), [value](const DrawPacket& packet) {
                const auto* text = std::get_if<TextPacket>(&packet.content);
                return text != nullptr && text->text->value == value;
            });
        };
        static_cast<void>(screen.keyboard.Focus(screen.canvas, node.Id(), &screen.host));
        Check(field.IsSearchBox() && shows(L"search"), "A focused empty search box shows its placeholder");

        const KeyboardResult typed = screen.Keys({Char(U'a'), Char(U' '), Char(U'b')});
        screen.Measure();
        Check(field.Text() == L"a b" && !shows(L"search"), "A search box takes characters, a space among them");
        Check(typed.captured && typed.leavesScreenKeys && typed.Captures('A') && typed.Captures(VK_SPACE),
              "Typed keys are the box's");
        constexpr std::array<std::uint16_t, 6> screenKeys{VK_RETURN, VK_ESCAPE, VK_LEFT, VK_UP, VK_RIGHT, VK_DOWN};
        for (const std::uint16_t key : screenKeys)
            Check(KeyboardResult::IsScreenKey(key) && !typed.Captures(key), "Screen keys are the Scene's");
        Check(typed.Captures(VK_HOME) && typed.Captures(VK_END) && typed.Captures(VK_DELETE),
              "Other editing keys stay the box's");

        screen.actions.clear();
        static_cast<void>(screen.Keys({Key(VK_LEFT), Key(VK_LEFT, true), Key(VK_LEFT, false, true), Key(VK_HOME),
                                       Key(VK_HOME, false, true), Key(VK_RETURN), Key(VK_ESCAPE)}));
        Check(field.Caret() == 3 && field.SelectionStart() == field.SelectionEnd(),
              "No key moves the caret from the end or selects from it");
        Check(field.HasKeyboardFocus() && field.Text() == L"a b" && screen.Count(ActionType::TextSubmitted) == 0 &&
                  screen.Count(ActionType::TextCanceled) == 0,
              "Enter and Escape report nothing and keep the focus");

        screen.Click(AtIndex(node, 0));
        screen.Click(AtIndex(node, 0));
        screen.pointer.Process(screen.canvas, {AtIndex(node, 2), true, true, true, false});
        static_cast<void>(screen.Keys());
        screen.pointer.Process(screen.canvas, {AtIndex(node, 0), true, true, false, false});
        screen.pointer.Process(screen.canvas, {AtIndex(node, 0), true, false, false, true});
        static_cast<void>(screen.Keys());
        Check(field.Caret() == 3 && field.SelectionStart() == field.SelectionEnd(),
              "A press, a drag and a double click leave the caret at the end");

        // The IME keeps the screen keys for as long as it composes, and for the turn that ends the composition.
        Check(!screen.Keys({Compose(L"ㅎ")}).leavesScreenKeys, "A turn that starts a composition keeps them");
        Check(screen.Keys().Captures(VK_DOWN), "So does a turn while composing");
        Check(screen.Keys({Commit(L"한"), {TextInputEvent::CompositionEnd{}}, Key(VK_RETURN)}).Captures(VK_RETURN),
              "And the turn whose Enter ended the composition");
        Check(!screen.Keys().Captures(VK_RETURN) && field.Text() == L"a b한", "The next turn leaves them again");
        static_cast<void>(screen.Keys({Compose(L"ㄱ")}));
        Check(screen.Keys({Compose(L""), {TextInputEvent::CompositionEnd{}}, Key(VK_ESCAPE)}).Captures(VK_ESCAPE),
              "An Escape that cancels a composition is the IME's");
        static_cast<void>(screen.Keys({Compose(L"ㄴ")}));
        screen.Click(AtIndex(node, 0));
        Check(!field.IsComposing() && field.Text() == L"a b한ㄴ" && field.Caret() == 5,
              "A press commits a composition and the caret stays at the end");

        static_cast<void>(screen.Keys({Key('A', true), Char(U'x'), Char(U' '), Char(U'y')}));
        Check(field.Text() == L"x y", "Select all and typing replace the search");
        static_cast<void>(screen.Keys({Key(VK_BACK, true)}));
        Check(field.Text() == L"x ", "Ctrl+Backspace deletes a word");
        field.SetText(L"");
        Check(shows(L"search"), "The placeholder returns with the empty text");

        field.SetSearchBox(false);
        const KeyboardResult plain = screen.Keys();
        Check(!plain.leavesScreenKeys && plain.Captures(VK_RETURN) && !shows(L"search"),
              "A plain field keeps every editing key and hides its placeholder while focused");
    }
}

int TestVisual2DTextField()
{
    failures = 0;
    TestTypingAndBlur();
    TestFocusedFrame();
    TestFocusMove();
    TestRemovedAndHidden();
    TestEscape();
    TestClipboard();
    TestMouse();
    TestWindowAndIme();
    TestNumberFieldAndFonts();
    TestLateCommits();
    TestKeysAndClusters();
    TestSearchBox();
    if (failures == 0)
        std::cout << "Visual2D text field: focus, IME, clipboard, mouse, window, fonts and search box passed.\n";
    return failures;
}

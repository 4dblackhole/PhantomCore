#include "Visual2DDropdownTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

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

    // Win32 Virtual-Key values the list handles.
    constexpr std::uint16_t KeyBack = 0x08, KeyTab = 0x09, KeyReturn = 0x0D, KeyEscape = 0x1B, KeyPageUp = 0x21,
                            KeyPageDown = 0x22, KeyEnd = 0x23, KeyHome = 0x24, KeyUp = 0x26, KeyDown = 0x28;

    [[nodiscard]] Point CenterOf(const Visual2DNode& node)
    {
        const Rect bounds = node.BoundsInCanvas();
        return {bounds.x + bounds.width * 0.5F, bounds.y + bounds.height * 0.5F};
    }

    [[nodiscard]] std::vector<std::wstring> Items(const std::size_t count)
    {
        std::vector<std::wstring> items;
        for (std::size_t i = 0; i < count; ++i)
            items.push_back(L"Item " + std::to_wstring(i));
        return items;
    }

    [[nodiscard]] std::size_t CountType(const std::vector<Action>& actions, const ActionType type)
    {
        std::size_t count = 0;
        for (const Action& action : actions)
            count += action.Type() == type ? 1 : 0;
        return count;
    }

    [[nodiscard]] std::size_t CountNodes(const Visual2DNode& node)
    {
        std::size_t count = 1;
        for (const auto& child : node.Children())
            count += CountNodes(*child);
        return count;
    }

    // Counts how the keyboard router turns text input on.
    class KeysHost final : public ITextInputHost
    {
    public:
        int activations{};
        int keyActivations{};
        void Activate() noexcept override { ++activations; }
        void ActivateKeys() noexcept override { ++keyActivations; }
        void Deactivate() noexcept override {}
        void CancelComposition() noexcept override {}
        void SetCompositionArea(TextInputArea) noexcept override {}
        [[nodiscard]] std::optional<std::wstring> ReadClipboardText() override { return std::nullopt; }
        bool WriteClipboardText(std::wstring_view) noexcept override { return true; }
        [[nodiscard]] std::optional<double> CaretBlinkSeconds() const noexcept override { return std::nullopt; }
        [[nodiscard]] DoubleClickSettings DoubleClick() const noexcept override { return {}; }
    };

    // A Canvas with its routers, driven one Update at a time.
    struct Screen
    {
        Visual2DCanvas canvas;
        Visual2DInputRouter pointer;
        Visual2DKeyboardRouter keyboard;
        // Borrowed for the screen's life; null runs without text input.
        ITextInputHost* host{};

        void Pointer(const Point at, const bool down, const bool pressed, const bool released, const float wheel = 0.0F)
        {
            PointerInput input;
            input.position = at;
            input.leftButtonDown = down;
            input.leftButtonPressed = pressed;
            input.leftButtonReleased = released;
            input.wheelDelta = wheel;
            pointer.Process(canvas, input);
            const KeyboardCanvas entry{&canvas, &pointer, {}};
            static_cast<void>(keyboard.Process({&entry, 1}, {{}, host}));
            canvas.Update(0.0);
        }
        void Click(const Point at)
        {
            Pointer(at, true, true, false);
            Pointer(at, false, false, true);
        }
        // secondsBefore pass before the keys come.
        KeyboardResult Keys(const std::vector<TextInputEvent>& events, const double secondsBefore = 0.0)
        {
            canvas.Update(secondsBefore);
            const KeyboardCanvas entry{&canvas, &pointer, {}};
            const KeyboardResult result = keyboard.Process({&entry, 1}, {events, host});
            canvas.Update(0.0);
            return result;
        }
        KeyboardResult Key(const std::uint16_t virtualKey)
        {
            return Keys({TextInputEvent{TextInputEvent::EditKey{virtualKey, false, false, false}}});
        }
    };

    [[nodiscard]] PopupListComponent* ListOf(DropdownComponent& dropdown)
    {
        Visual2DNode* list = dropdown.List();
        return list != nullptr ? list->GetComponent<PopupListComponent>() : nullptr;
    }

    [[nodiscard]] PopupListComponent* ListOfBox(DropdownComponent& dropdown)
    {
        return ListOf(dropdown);
    }

    // Types text into the focused search field, one character event each.
    void Type(Screen& screen, const std::wstring_view text)
    {
        std::vector<TextInputEvent> events;
        for (const wchar_t character : text)
            events.push_back(TextInputEvent{TextInputEvent::Character{static_cast<char32_t>(character)}});
        static_cast<void>(screen.Keys(events));
    }

    [[nodiscard]] std::wstring RowText(DropdownComponent& dropdown)
    {
        // The first shown row's label (the empty row's text when nothing is shown).
        std::wstring text;
        const auto visit = [&text](const auto& self, const Visual2DNode& node) -> void {
            if (!text.empty() || !node.IsVisible())
                return;
            if (node.Name() == "Label")
            {
                if (const auto* label = node.GetComponent<TextVisualComponent>())
                    text = label->Text();
                return;
            }
            for (const auto& child : node.Children())
                self(self, *child);
        };
        visit(visit, *dropdown.List());
        return text;
    }

    [[nodiscard]] float ListOffset(DropdownComponent& dropdown)
    {
        Visual2DNode* list = dropdown.List();
        if (list == nullptr)
            return -1.0F;
        for (const auto& child : list->Children())
        {
            if (const auto* view = child->GetComponent<ScrollViewComponent>())
                return view->Offset();
        }
        return -1.0F;
    }

    // Open, scroll with the wheel, choose; the list opens again with the chosen row in view.
    void TestOpenScrollChoose()
    {
        Screen screen;
        DropdownStyle style;
        Visual2DNode& box = CreateDropdown(screen.canvas.Root(), {-100, 200, 200, 30}, Items(100), style, "Box");
        auto& dropdown = *box.GetComponent<DropdownComponent>();
        Check(!dropdown.IsOpen() && dropdown.SelectedIndex() == 0, "A new drop-down is closed on its first item");
        screen.Click(CenterOf(box));
        Check(dropdown.IsOpen() && screen.canvas.Overlays().OpenCount() == 1, "A click opens the list in the overlay layer");
        Check(screen.keyboard.FocusedNode() == dropdown.List()->Id() && !ListOfBox(dropdown)->SearchField().has_value(),
              "The open list takes the keyboard; its search field waits for the first text");
        const Rect list = dropdown.List()->BoundsInCanvas();
        Check(list.y + list.height <= box.BoundsInCanvas().y + 0.01F && list.width >= 200.0F,
              "The list opens under the box, at least as wide as it");
        Check(list.height == style.list.rowHeight * style.list.visibleRows + style.list.padding * 2.0F,
              "A long list shows eight and a half rows");
        const Point inList{list.x + 40.0F, list.y + list.height - style.list.padding - style.list.rowHeight * 0.5F};
        screen.Pointer(inList, false, false, false, -10.0F);
        Check(ListOffset(dropdown) == style.list.rowHeight * 10.0F, "The wheel scrolls the list a row per unit");
        screen.Click(inList);
        const auto actions = screen.canvas.TakeActions();
        Check(dropdown.SelectedIndex() == 10 && !dropdown.IsOpen(), "A click on a row chooses it and closes the list");
        const auto choice = std::ranges::find_if(actions, [](const Action& action) {
            return action.Type() == ActionType::SelectionChanged;
        });
        Check(CountType(actions, ActionType::SelectionChanged) == 1 && choice != actions.end() &&
                  choice->source == box.Id() && choice->SelectedIndex() == 10,
              "The choice is reported from the box");
        Check(!screen.keyboard.HasFocus(), "A closed list gives the keyboard up");
        screen.Click(CenterOf(box));
        const float offset = ListOffset(dropdown);
        Check(offset == style.list.rowHeight * 7.0F && ListOf(dropdown)->Active() == 10,
              "Opening again shows the chosen row three rows below the top");
        dropdown.Close();
        screen.canvas.Update(0.0);
        Check(!dropdown.IsOpen() && screen.canvas.Overlays().OpenCount() == 0, "Close closes without an action");
        Check(CountType(screen.canvas.TakeActions(), ActionType::Dismissed) == 0, "Close reports nothing");
    }

    // Where the list goes and how many rows it has.
    void TestPlacementAndCounts()
    {
        Screen screen;
        const Size canvas = screen.canvas.LogicalSize();
        Visual2DNode& low = CreateDropdown(screen.canvas.Root(), {0, -canvas.height * 0.5F + 20.0F, 150, 30}, Items(5));
        auto& lowDropdown = *low.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(low));
        const Rect above = lowDropdown.List()->BoundsInCanvas();
        Check(above.y >= low.BoundsInCanvas().y + low.BoundsInCanvas().height - 0.01F,
              "Without room below the list opens above the box");
        lowDropdown.Close();

        Visual2DNode& right = CreateDropdown(screen.canvas.Root(), {canvas.width * 0.5F - 60.0F, 0, 50, 30}, Items(3));
        auto& rightDropdown = *right.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(right));
        const Rect inside = rightDropdown.List()->BoundsInCanvas();
        Check(inside.x + inside.width <= canvas.width * 0.5F + 0.01F, "The list never runs past the Canvas's edge");
        rightDropdown.Close();

        Visual2DNode& empty = CreateDropdown(screen.canvas.Root(), {-300, 0, 150, 30}, {});
        auto& emptyDropdown = *empty.GetComponent<DropdownComponent>();
        Check(emptyDropdown.SelectedIndex() == 0 && !emptyDropdown.SetSelectedIndex(0), "An empty box has nothing to select");
        screen.Click(CenterOf(empty));
        const Rect one = emptyDropdown.List()->BoundsInCanvas();
        Check(one.height == emptyDropdown.Style().list.rowHeight + emptyDropdown.Style().list.padding * 2.0F,
              "An empty list shows its one 'No items' row");
        screen.Key(KeyReturn);
        screen.Click({one.x + 40.0F, one.y + one.height * 0.5F});
        Check(CountType(screen.canvas.TakeActions(), ActionType::SelectionChanged) == 0,
              "Nothing in an empty list can be chosen");
        emptyDropdown.Close();

        Visual2DNode& single = CreateDropdown(screen.canvas.Root(), {-300, 100, 150, 30}, Items(1));
        auto& singleDropdown = *single.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(single));
        const Rect only = singleDropdown.List()->BoundsInCanvas();
        screen.Pointer({only.x + 20.0F, only.y + only.height * 0.5F}, false, false, false, -3.0F);
        Check(singleDropdown.IsOpen() && ListOffset(singleDropdown) == 0.0F, "A one-row list keeps the wheel and stays");
        singleDropdown.Close();

        Visual2DNode& off = CreateDropdown(screen.canvas.Root(), {-300, -100, 150, 30}, Items(3));
        off.SetEnabled(false);
        screen.Click(CenterOf(off));
        Check(!off.GetComponent<DropdownComponent>()->IsOpen(), "A disabled box does not open");
    }

    // The list while it is open: new items, a removed box, a Scene leaving, a press outside, another list.
    void TestWhileOpen()
    {
        Screen screen;
        Visual2DNode& below = CreateButton(screen.canvas.Root(), {200, -200, 200, 100}, L"Below");
        Visual2DNode& box = CreateDropdown(screen.canvas.Root(), {-100, 200, 200, 30}, Items(20), {}, "Box");
        auto& dropdown = *box.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(box));
        static_cast<void>(dropdown.SetSelectedIndex(15));
        dropdown.SetItems(Items(3));
        screen.canvas.Update(0.0);
        Check(!dropdown.IsOpen() && dropdown.SelectedIndex() == 0 && dropdown.Items().size() == 3,
              "New items close the open list and reset a selection that no longer fits");

        screen.Click(CenterOf(box));
        screen.Click(CenterOf(below));
        const auto outside = screen.canvas.TakeActions();
        Check(!dropdown.IsOpen() && CountType(outside, ActionType::Dismissed) == 1 &&
                  CountType(outside, ActionType::Clicked) == 0,
              "A press outside closes the list and never reaches the button below");
        screen.Click(CenterOf(box));
        screen.Pointer(CenterOf(below), false, false, false, -1.0F);
        Check(!dropdown.IsOpen() && CountType(screen.canvas.TakeActions(), ActionType::Dismissed) == 1,
              "A wheel turn outside closes the list too");

        Visual2DNode& other = CreateDropdown(screen.canvas.Root(), {-400, 200, 200, 30}, Items(4), {}, "Other");
        auto& second = *other.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(box));
        Check(second.Open(screen.canvas.Overlays()) && !dropdown.IsOpen() &&
                  screen.canvas.Overlays().OpenCount() == 1,
              "Opening another list closes the open one");
        Check(CountType(screen.canvas.TakeActions(), ActionType::Dismissed) == 1, "The closed one reports Dismissed");
        screen.canvas.Overlays().CloseAll();
        screen.canvas.Update(0.0);
        Check(!second.IsOpen() && screen.canvas.Overlays().OpenCount() == 0, "A Scene leaving closes every list");

        screen.Click(CenterOf(box));
        Check(screen.canvas.RemoveNode(box.Id()), "The box can be removed while its list is open");
        screen.canvas.Update(0.0);
        Check(screen.canvas.Overlays().OpenCount() == 0, "A list whose box left the tree closes by itself");
        static_cast<void>(screen.Key(KeyEscape));
        Check(!screen.keyboard.HasFocus(), "The removed list's focus is gone");
    }

    // Keys.
    void TestKeys()
    {
        Screen screen;
        std::vector<std::wstring> names{L"Apple", L"Banana", L"Blueberry", L"Cherry", L"blackberry", L"Date"};
        for (std::size_t i = 0; i < 20; ++i)
            names.push_back(L"Zebra " + std::to_wstring(i));
        Visual2DNode& box = CreateDropdown(screen.canvas.Root(), {-100, 200, 200, 30}, names, {}, "Box");
        auto& dropdown = *box.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(box));
        screen.Key(KeyDown);
        screen.Key(KeyDown);
        Check(ListOf(dropdown)->Active() == 2, "Down moves the pointed row");
        const KeyboardResult result = screen.Key(KeyReturn);
        const auto chosen = screen.canvas.TakeActions();
        Check(result.captured && dropdown.SelectedIndex() == 2 && !dropdown.IsOpen() &&
                  CountType(chosen, ActionType::SelectionChanged) == 1,
              "Down, Down, Enter chooses the third item; the keys are the list's");

        screen.Click(CenterOf(box));
        screen.Key(KeyDown);
        screen.Key(KeyEscape);
        Check(dropdown.SelectedIndex() == 2 && !dropdown.IsOpen() &&
                  CountType(screen.canvas.TakeActions(), ActionType::Dismissed) == 1,
              "Escape closes and keeps the value");
        screen.Click(CenterOf(box));
        screen.Key(KeyTab);
        Check(!dropdown.IsOpen(), "Tab closes the list");

        screen.Click(CenterOf(box));
        screen.Key(KeyEnd);
        Check(ListOf(dropdown)->Active() == names.size() - 1 && ListOffset(dropdown) > 0.0F,
              "End points at the last item and scrolls to it");
        screen.Key(KeyPageUp);
        Check(ListOf(dropdown)->Active() == names.size() - 9, "Page Up moves eight rows");
        screen.Key(KeyHome);
        Check(ListOf(dropdown)->Active() == 0 && ListOffset(dropdown) == 0.0F, "Home points at the first item");
        screen.Key(KeyPageDown);
        Check(ListOf(dropdown)->Active() == 8, "Page Down moves eight rows");

    }

    // Typed text filters the open list (osu!lazer's drop-down): words anywhere in an item, case ignored.
    // The search fold shared by every search: Unicode case, white space and Hangul letters.
    void TestSearchText()
    {
        const auto same = [](const std::wstring_view upper, const std::wstring_view lower) {
            return SearchFold(upper) == SearchFold(lower);
        };
        Check(same(L"\u00C9", L"\u00E9") && same(L"\u00C4", L"\u00E4"), "Accented capitals fold to small letters");
        Check(same(L"\u0416\u0418", L"\u0436\u0438"), "Cyrillic folds");
        Check(same(L"\uFF21", L"\uFF41"), "Fullwidth capitals fold");
        Check(SearchWords(L"a\u3000b\tc").size() == 3 && SearchWords(L" \u3000 \t").empty(),
              "Words split at every white space, the ideographic one too; white space alone is no search");
        // Hangul in every stage of composition matches the finished word: HANGUK.
        const std::wstring hanguk = SearchFold(L"\uD55C\uAD6D");
        for (const std::wstring_view typed : {std::wstring_view{L"\u314E"}, std::wstring_view{L"\uD558"},
                                              std::wstring_view{L"\uD55C"}, std::wstring_view{L"\uD55C\u3131"},
                                              std::wstring_view{L"\uD55C\uAD6C"}})
            Check(ContainsSearchWords(hanguk, SearchWords(typed)), "Hangul being composed matches the finished word");
        Check(ContainsSearchWords(SearchFold(L"\uACFC"), SearchWords(L"\uACE0")),
              "A compound vowel matches its first letter typed (GO in GWA)");
        Check(ContainsSearchWords(SearchFold(L"\uB2ED"), SearchWords(L"\uB2EC")),
              "A compound final matches its first letter typed (DAL in DALK)");
        Check(!ContainsSearchWords(SearchFold(L"\uD55C\uAD6D"), SearchWords(L"\uAE00")), "Another syllable does not match");
    }

    void TestSearch()
    {
        // The host before the screen: the screen's keyboard router borrows it, so it must go first.
        KeysHost host;
        Screen screen;
        screen.host = &host;
        std::vector<std::wstring> names{L"Apple", L"Banana", L"Blueberry", L"Cherry", L"blackberry", L"Date"};
        for (std::size_t i = 0; i < 20; ++i)
            names.push_back(L"Zebra " + std::to_wstring(i));
        Visual2DNode& box = CreateDropdown(screen.canvas.Root(), {-100, 200, 200, 30}, names, {}, "Box");
        auto& dropdown = *box.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(box));
        auto* list = ListOf(dropdown);
        Check(host.activations == 1 && host.keyActivations == 0, "A list with a search takes typed text with the IME on");
        const float height = dropdown.List()->BoundsInCanvas().height;

        Type(screen, L"an");
        const Visual2DNode* fieldNode = screen.canvas.FindNode(list->SearchField().value_or(0));
        const Rect boxRect = box.BoundsInCanvas();
        const Rect fieldRect = fieldNode != nullptr ? fieldNode->BoundsInCanvas() : Rect{};
        const float beforeChevron = boxRect.width - dropdown.Style().arrowRoom;
        Check(fieldNode != nullptr && fieldNode->IsVisible() && std::abs(fieldRect.x - boxRect.x) < 0.01F &&
                  std::abs(fieldRect.width - beforeChevron) < 0.01F,
              "The first text makes the search field over the box, short of its chevron");
        Check(screen.keyboard.FocusedNode() == dropdown.List()->Id() &&
                  fieldNode->GetComponent<TextFieldComponent>()->HasKeyboardFocus(),
              "The list keeps the keyboard and hands it to its field");
        Check(list->Search() == L"an" && list->ShownItems() == std::vector<std::size_t>{1} && list->Active() == 1,
              "Text keeps the items that contain it and points at the first");
        Check(dropdown.List()->BoundsInCanvas().height == height, "The list keeps its size while it filters");
        screen.Key(KeyBack);
        screen.Key(KeyBack);
        Type(screen, L"BERRY");
        Check(list->ShownItems() == std::vector<std::size_t>{2, 4} && list->Active() == 2, "Case is ignored");
        screen.Key(KeyDown);
        Check(list->Active() == 4, "Down moves among the shown items");
        screen.Key(KeyDown);
        Check(list->Active() == 4, "and stops at the last one shown");
        screen.Key(KeyHome);
        Check(list->Active() == 4, "Home edits the search (it holds text), not the list");
        screen.Key(KeyReturn);
        Check(dropdown.SelectedIndex() == 4 && !dropdown.IsOpen() &&
                  CountType(screen.canvas.TakeActions(), ActionType::SelectionChanged) == 1,
              "Enter chooses the pointed shown item");

        screen.Click(CenterOf(box));
        list = ListOf(dropdown);
        Check(list->Search().empty() && list->ShownItems().size() == names.size(), "A list opens again without search");
        Type(screen, L"zebra 1");
        Check(list->ShownItems().size() == 11 && list->Active() == 7, "Every word must match, anywhere in the item");
        static_cast<void>(screen.canvas.TakeActions());
        Type(screen, L"x");
        Check(list->ShownItems().empty() && !list->Active().has_value() && RowText(dropdown) == L"No matches",
              "Without a match the list shows one empty row");
        screen.Key(KeyReturn);
        Check(dropdown.IsOpen() && CountType(screen.canvas.TakeActions(), ActionType::SelectionChanged) == 0,
              "Enter chooses nothing without a match");
        screen.Key(KeyEscape);
        const Visual2DNode* emptied = screen.canvas.FindNode(list->SearchField().value_or(0));
        Check(dropdown.IsOpen() && list->Search().empty() && list->ShownItems().size() == names.size() &&
                  screen.keyboard.FocusedNode() == dropdown.List()->Id() && emptied != nullptr && !emptied->IsVisible(),
              "The first Escape empties and hides the search and keeps the list and the keyboard");
        Check(list->Active() == 4, "An emptied search points at the chosen item again");
        Check(CountType(screen.canvas.TakeActions(), ActionType::Dismissed) == 0, "and reports nothing");
        screen.Key(KeyEscape);
        Check(!dropdown.IsOpen() && dropdown.SelectedIndex() == 4 &&
                  CountType(screen.canvas.TakeActions(), ActionType::Dismissed) == 1,
              "The second Escape closes the list and keeps the value");

        // White space alone is no search; the ideographic space splits words; accents fold.
        screen.Click(CenterOf(box));
        list = ListOf(dropdown);
        Type(screen, L" ");
        const Visual2DNode* spaced = screen.canvas.FindNode(list->SearchField().value_or(0));
        Check(spaced != nullptr && !spaced->IsVisible() && list->ShownItems().size() == names.size() &&
                  list->Active() == dropdown.SelectedIndex(),
              "White space alone is no search: the field stays hidden and the chosen item stays pointed");
        screen.Key(KeyEscape);
        Type(screen, L"zebra\u30001");
        Check(list->ShownItems().size() == 11, "The ideographic space splits words");
        // The field's own reports stay inside the list.
        const auto reports = screen.canvas.TakeActions();
        Check(std::ranges::none_of(reports, [&](const Action& action) { return action.source == spaced->Id(); }),
              "The search field's text and focus reports stay inside the list");
        // Rebuilt while filtered (a new scale), the list stays at the pointed row.
        screen.Key(KeyDown);
        screen.Key(KeyDown);
        DropdownStyle smaller;
        smaller.list.rowHeight = 20.0F;
        dropdown.SetStyle(smaller);
        Check(ListOffset(dropdown) == 40.0F && list->Active() == list->ShownItems()[2],
              "A list rebuilt while filtered shows its pointed row, not the chosen one");
        dropdown.SetStyle({});
        // A press inside the list (its padding) keeps the keyboard and the IME as they are.
        const int activations = host.activations;
        const Rect inside = dropdown.List()->BoundsInCanvas();
        screen.Click({inside.x + 20.0F, inside.y + 1.0F});
        Check(dropdown.IsOpen() && screen.keyboard.FocusedNode() == dropdown.List()->Id() &&
                  host.activations == activations && list->Search() == L"zebra\u30001",
              "A press inside the list keeps its keyboard, IME and search");
        dropdown.Close();
        screen.canvas.Update(0.0);

        Visual2DNode& accented = CreateDropdown(screen.canvas.Root(), {-400, -200, 200, 30},
                                                {L"\u00C9clair", L"Apple", L"\u0416ar"}, {}, "Accented");
        auto& accentedBox = *accented.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(accented));
        Type(screen, L"\u00E9");
        Check(ListOf(accentedBox)->ShownItems() == std::vector<std::size_t>{0}, "An accented letter finds its capital");
        screen.Key(KeyEscape);
        Type(screen, L"\u0436");
        Check(ListOf(accentedBox)->ShownItems() == std::vector<std::size_t>{2}, "Cyrillic finds its capital");
        accentedBox.Close();
        screen.canvas.Update(0.0);

        // Hangul composition narrows step by step and does not jump while the items stay the same.
        Visual2DNode& words = CreateDropdown(screen.canvas.Root(), {-400, 100, 200, 30},
                                             {L"\uD55C\uAD6D", L"\uD55C\uAE00", L"\uD558\uB298"}, {}, "Words");
        auto& wordsBox = *words.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(words));
        list = ListOf(wordsBox);
        const auto compose = [&](const std::wstring& text) {
            static_cast<void>(screen.Keys({TextInputEvent{TextInputEvent::CompositionUpdate{text, 1, 0, 1}}}));
            return list->ShownItems().size();
        };
        Check(compose(L"\u314E") == 3, "HIEUH keeps every item");
        screen.Key(KeyDown);
        Check(compose(L"\uD558") == 3 && list->Active() == 1, "HA keeps them and the pointed row stays");
        Check(compose(L"\uD55C") == 3 && list->Active() == 1, "HAN still keeps HANEUL (its NIEUN begins the next syllable)");
        static_cast<void>(screen.Keys({TextInputEvent{TextInputEvent::CompositionCommit{L"\uD55C"}},
                                       TextInputEvent{TextInputEvent::CompositionUpdate{L"\u3131", 1, 0, 1}}}));
        Check(list->ShownItems() == std::vector<std::size_t>{0, 1}, "HAN and a KIYEOK in composition keep HANGUK and HANGEUL");
        Check(compose(L"\uAD6C") == 1 && list->ShownItems().front() == 0, "HAN GU keeps HANGUK");
        wordsBox.Close();
        screen.canvas.Update(0.0);

        // Hangul in an IME composition filters before it is committed.
        Visual2DNode& korean = CreateDropdown(screen.canvas.Root(), {-400, 200, 200, 30},
                                              {L"\uBC14\uB098\uB098", L"\uC0AC\uACFC", L"\uBC14\uB2E4"}, {}, "Korean");
        auto& koreanBox = *korean.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(korean));
        list = ListOf(koreanBox);
        static_cast<void>(screen.Keys({TextInputEvent{TextInputEvent::CompositionUpdate{L"\uBC14", 1, 0, 1}}}));
        Check(list->Search() == L"\uBC14" && list->ShownItems() == std::vector<std::size_t>{0, 2},
              "A composition filters the list before it is committed");
        static_cast<void>(screen.Keys({TextInputEvent{TextInputEvent::CompositionCommit{L"\uBC14"}},
                                       TextInputEvent{TextInputEvent::CompositionUpdate{L"\uB098", 1, 0, 1}}}));
        Check(list->ShownItems() == std::vector<std::size_t>{0}, "The next syllable in composition narrows it");
        static_cast<void>(screen.Keys({TextInputEvent{TextInputEvent::CompositionEnd{}}}));
        Check(list->Search() == L"\uBC14" && list->ShownItems().size() == 2, "A dropped composition widens it again");

        // A press on the box area closes the list, with or without a search; the chevron stays in view.
        Type(screen, L"x");
        screen.Click(CenterOf(korean));
        Check(!koreanBox.IsOpen() && CountType(screen.canvas.TakeActions(), ActionType::Dismissed) == 1,
              "A press on the search closes the list like a press on the box");

        // The box moves while its list stays pinned to the Canvas's right edge: the search follows the box.
        const Size canvasSize = screen.canvas.LogicalSize();
        Visual2DNode& pinned = CreateDropdown(screen.canvas.Root(), {canvasSize.width * 0.5F - 60.0F, -300, 50, 30},
                                              Items(3), {}, "Pinned");
        auto& pinnedBox = *pinned.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(pinned));
        Type(screen, L"1");
        const Rect listBefore = pinnedBox.List()->BoundsInCanvas();
        pinned.SetPosition({canvasSize.width * 0.5F - 55.0F, -300});
        screen.canvas.Update(0.0);
        const Rect listAfter = pinnedBox.List()->BoundsInCanvas();
        const Visual2DNode* pinnedField = screen.canvas.FindNode(ListOf(pinnedBox)->SearchField().value_or(0));
        Check(listAfter.x == listBefore.x && pinnedField != nullptr &&
                  std::abs(pinnedField->BoundsInCanvas().x - pinned.BoundsInCanvas().x) < 0.01F,
              "A box that moves under a pinned list takes its search field along");
        pinnedBox.Close();
        screen.canvas.Update(0.0);

        // A few items follow the same rule; new items while open close the list and its search.
        Visual2DNode& few = CreateDropdown(screen.canvas.Root(), {-400, 0, 200, 30}, Items(3), {}, "Few");
        auto& fewBox = *few.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(few));
        Type(screen, L"2");
        Check(ListOf(fewBox)->ShownItems() == std::vector<std::size_t>{2}, "A short list filters the same way");
        fewBox.SetItems(Items(5));
        static_cast<void>(screen.Key(KeyDown));
        Check(!fewBox.IsOpen() && !screen.keyboard.HasFocus() && screen.canvas.Overlays().OpenCount() == 0,
              "New items while open close the list and its search");
        screen.Click(CenterOf(few));
        Check(ListOf(fewBox)->Search().empty() && ListOf(fewBox)->ShownItems().size() == 5,
              "The list opens again with the new items and no search");
        fewBox.Close();
    }

    // A disabled row is never the pointed one: not under a resting pointer after a scroll, not under the pointer, not
    // as a search's first match. Enter then chooses nothing.
    void TestDisabledRows()
    {
        // The host before the screen: the screen's keyboard router borrows it, so it must go first.
        KeysHost host;
        Screen screen;
        screen.host = &host;
        DropdownStyle style;
        Visual2DNode& box = CreateDropdown(screen.canvas.Root(), {-100, 200, 200, 30}, Items(30), style, "Box");
        auto& dropdown = *box.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(box));
        PopupListComponent* list = ListOf(dropdown);
        std::vector<PopupRowMarks> marks(30);
        for (const std::size_t off : {std::size_t{1}, std::size_t{4}, std::size_t{6}})
            marks[off].enabled = false;
        list->SetRowMarks(marks);
        const float rowHeight = style.list.rowHeight;
        const Rect bounds = dropdown.List()->BoundsInCanvas();
        const auto rowAt = [&](const float row) {
            return Point{bounds.x + 40.0F, bounds.y + bounds.height - style.list.padding - rowHeight * (row + 0.5F)};
        };
        screen.Pointer(rowAt(2.0F), false, false, false);
        Check(list->Active() == 2, "The pointer points at an enabled row");
        screen.Pointer(rowAt(2.0F), false, false, false, -2.0F);
        Check(!list->Active().has_value(), "A scroll that brings a disabled row under the pointer points at nothing");
        screen.Key(0x0D);
        Check(dropdown.SelectedIndex() == 0 && dropdown.IsOpen(), "Enter with nothing pointed at chooses nothing");
        screen.Pointer(rowAt(3.0F), false, false, false);
        Check(list->Active() == 5, "The next enabled row under the pointer is pointed at");
        screen.Pointer(rowAt(4.0F), false, false, false);
        Check(!list->Active().has_value(), "Moving onto a disabled row leaves no pointed row behind");
        screen.Click(rowAt(4.0F));
        Check(dropdown.SelectedIndex() == 0 && dropdown.IsOpen(), "A click on a disabled row chooses nothing");
        Type(screen, L"1");
        Check(list->Active() == 10, "A search whose first match is disabled points at the first enabled match");
        screen.Key(KeyUp);
        Check(list->Active() == 10, "The keys do not reach the disabled match above it");
        screen.Key(0x1B);
        screen.Key(0x1B);
        Check(!dropdown.IsOpen(), "Escape twice closes");
    }

    // An open list follows its box (selection, style, scale), the pointer after a scroll, typed text and the room it has.
    void TestOpenListFollows()
    {
        // The host before the screen: the screen's keyboard router borrows it, so it must go first.
        KeysHost host;
        Screen screen;
        screen.host = &host;
        DropdownStyle style;
        Visual2DNode& box = CreateDropdown(screen.canvas.Root(), {-100, 200, 200, 30}, Items(30), style, "Box");
        auto& dropdown = *box.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(box));
        Check(host.activations == 1 && host.keyActivations == 0, "An open list takes typed text with the IME on");

        const float rowHeight = style.list.rowHeight;
        const Rect list = dropdown.List()->BoundsInCanvas();
        const Point onThird{list.x + 40.0F, list.y + list.height - style.list.padding - rowHeight * 2.5F};
        screen.Pointer(onThird, false, false, false);
        Check(ListOf(dropdown)->Active() == 2, "The pointer points at the row under it");
        screen.Pointer(onThird, false, false, false, -2.0F);
        Check(ListOf(dropdown)->Active() == 4, "After a scroll the pointed row is the one now under the pointer");
        screen.Key(KeyDown);
        Check(ListOf(dropdown)->Active() == 5, "The keys move on from there");
        screen.Key(0x0D);
        Check(dropdown.SelectedIndex() == 5, "Enter chooses the row the keys point at");

        screen.Click(CenterOf(box));
        Check(dropdown.SetSelectedIndex(20) && ListOf(dropdown)->Chosen() == 20 && ListOf(dropdown)->Active() == 20 &&
                  ListOffset(dropdown) <= rowHeight * 20.0F && ListOffset(dropdown) + rowHeight * 8.0F >= rowHeight * 20.0F,
              "A new value while open is chosen, pointed at and shown in the list");
        DropdownStyle smaller = style;
        smaller.list.rowHeight = 20.0F;
        dropdown.SetStyle(smaller);
        Check(dropdown.IsOpen() && dropdown.List()->BoundsInCanvas().height == 20.0F * 8.5F + smaller.list.padding * 2.0F,
              "A new style while open rebuilds the list");
        box.Transform().SetScale(2.0F, 2.0F, 1.0F);
        screen.canvas.Update(0.0);
        Check(dropdown.List()->BoundsInCanvas().height == (20.0F * 8.5F + smaller.list.padding * 2.0F) * 2.0F,
              "A box that grows on screen grows its open list");
        box.Transform().SetScale(1.0F, 1.0F, 1.0F);
        screen.canvas.Update(0.0);
        // A box scaled to nothing has a list without height. The Update returns (the row count came from 0 / 0 and
        // rows were made without end), and the list comes back with the box.
        box.Transform().SetScale(0.0F, 0.0F, 1.0F);
        screen.canvas.Update(0.0);
        Check(dropdown.IsOpen() && dropdown.List()->BoundsInCanvas().height == 0.0F,
              "A box scaled to nothing keeps its open list, without height");
        box.Transform().SetScale(1.0F, 1.0F, 1.0F);
        screen.canvas.Update(0.0);
        Check(dropdown.List()->BoundsInCanvas().height == 20.0F * 8.5F + smaller.list.padding * 2.0F,
              "The list comes back with its box");

        static_cast<void>(screen.Keys({TextInputEvent{TextInputEvent::CompositionUpdate{L"Item 1", 6, 0, 6}},
                                       TextInputEvent{TextInputEvent::CompositionCommit{L"Item 1"}}}));
        // Words: "Item" and "1" (Item 1, 10 to 19 and 21).
        Check(ListOf(dropdown)->Active() == 1 && ListOf(dropdown)->ShownItems().size() == 12,
              "Committed text filters the open list by its words");
        box.Transform().SetScale(2.0F, 2.0F, 1.0F);
        screen.canvas.Update(0.0);
        Check(ListOf(dropdown)->Search() == L"Item 1" && ListOf(dropdown)->ShownItems().size() == 12,
              "A new scale keeps the search");
        box.Transform().SetScale(1.0F, 1.0F, 1.0F);
        screen.canvas.Update(0.0);
        dropdown.Close();

        // Neither side has room for 30 rows: the list opens on the roomier side, as tall as that side, and scrolls.
        DropdownStyle tall = style;
        tall.list.visibleRows = 30.0F;
        const Size canvas = screen.canvas.LogicalSize();
        Visual2DNode& middle = CreateDropdown(screen.canvas.Root(), {-500, 40, 150, 30}, Items(30), tall, "Middle");
        auto& cramped = *middle.GetComponent<DropdownComponent>();
        screen.Click(CenterOf(middle));
        const Rect fitted = cramped.List()->BoundsInCanvas();
        Check(fitted.y >= -canvas.height * 0.5F + tall.screenMargin - 0.01F &&
                  fitted.y + fitted.height <= canvas.height * 0.5F - tall.screenMargin + 0.01F,
              "A list with room on neither side stays inside the Canvas");
        Check(fitted.y + fitted.height <= 40.0F + 0.01F && fitted.height < 30.0F * rowHeight,
              "It opens on the roomier side (below here), shorter");
        screen.Pointer({fitted.x + 40.0F, fitted.y + fitted.height * 0.5F}, false, false, false, -3.0F);
        Check(ListOffset(cramped) == rowHeight * 3.0F, "The rest of a shortened list scrolls");
        cramped.Close();
    }

    // Short stress: many opens and closes leave nothing behind; a list of 10,000 items opens quickly.
    void TestStress()
    {
        using Clock = std::chrono::steady_clock;
        Screen screen;
        Visual2DNode& box = CreateDropdown(screen.canvas.Root(), {-100, 200, 200, 30}, Items(40), {}, "Box");
        auto& dropdown = *box.GetComponent<DropdownComponent>();
        const std::size_t nodes = CountNodes(screen.canvas.Root());
        const auto openStart = Clock::now();
        for (int round = 0; round < 10000; ++round)
        {
            static_cast<void>(dropdown.Open(screen.canvas.Overlays()));
            screen.canvas.Update(0.0);
            dropdown.Close();
            screen.canvas.Update(0.0);
        }
        const double openMs = std::chrono::duration<double, std::milli>(Clock::now() - openStart).count();
        Check(CountNodes(screen.canvas.Root()) == nodes && screen.canvas.Overlays().OpenCount() == 0,
              "10,000 opens and closes leave the tree as it was");

        dropdown.SetItems(Items(10000));
        static_cast<void>(dropdown.SetSelectedIndex(9000));
        const auto bigStart = Clock::now();
        static_cast<void>(dropdown.Open(screen.canvas.Overlays()));
        screen.canvas.Update(0.0);
        const double bigMs = std::chrono::duration<double, std::milli>(Clock::now() - bigStart).count();
        Check(dropdown.IsOpen() && ListOf(dropdown)->Active() == 9000 && CountNodes(*dropdown.List()) < 200,
              "A list of 10,000 items keeps nodes only for the rows in view");
        // Rows of a list without group rules (every drop-down) carry no rule node.
        const auto rules = [](const auto& self, const Visual2DNode& node) -> std::size_t {
            std::size_t count = node.Name() == "Rule" ? 1 : 0;
            for (const auto& child : node.Children())
                count += self(self, *child);
            return count;
        };
        Check(rules(rules, *dropdown.List()) == 0, "A drop-down's rows make no rule nodes");
        // One character typed into the search of 10,000 items (the first search also folds the items once), then a
        // second one.
        const auto searchList = [&](const std::wstring& text) {
            const auto start = Clock::now();
            ListOf(dropdown)->SetSearch(text);
            screen.canvas.Update(0.0);
            return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        };
        const double firstMs = searchList(L"9");
        const double nextMs = searchList(L"99");
        Check(ListOf(dropdown)->ShownItems().size() == 280 && CountNodes(*dropdown.List()) < 220,
              "A search of 10,000 items keeps nodes only for the rows in view");
        // An open list of 10,000 items does not measure its items every frame.
        const auto framesStart = Clock::now();
        for (int frame = 0; frame < 1000; ++frame)
            screen.canvas.Update(0.0);
        const double framesMs = std::chrono::duration<double, std::milli>(Clock::now() - framesStart).count();
        std::cout << "Dropdown stress: 10,000 open/close " << openMs << " ms, open of 10,000 items " << bigMs
                  << " ms, search of 10,000 items " << firstMs << " ms, next letter " << nextMs << " ms, 1,000 frames open "
                  << framesMs << " ms" << std::endl;
    }
}

int TestVisual2DDropdown()
{
    failures = 0;
    TestOpenScrollChoose();
    TestPlacementAndCounts();
    TestWhileOpen();
    TestKeys();
    TestSearchText();
    TestSearch();
    TestOpenListFollows();
    TestDisabledRows();
    TestStress();
    if (failures == 0)
        std::cout << "Visual2D drop-down: open, scroll, choose, placement, counts, while open, keys, search and stress passed."
                  << std::endl;
    return failures;
}

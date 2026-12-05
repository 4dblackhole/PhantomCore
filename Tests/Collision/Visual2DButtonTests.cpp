#include "Visual2DButtonTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <string>
#include <string_view>
#include <variant>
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

    [[nodiscard]] Point CenterOf(const Visual2DNode& node)
    {
        const Rect bounds = node.BoundsInCanvas();
        return {bounds.x + bounds.width * 0.5F, bounds.y + bounds.height * 0.5F};
    }

    [[nodiscard]] std::size_t CountType(const std::vector<Action>& actions, const ActionType type)
    {
        return static_cast<std::size_t>(
            std::ranges::count_if(actions, [type](const Action& action) { return action.Type() == type; }));
    }

    // A Canvas with its routers, driven one Update at a time.
    struct Screen
    {
        Visual2DCanvas canvas;
        Visual2DInputRouter pointer;
        Visual2DKeyboardRouter keyboard;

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
            static_cast<void>(keyboard.Process({&entry, 1}, {}));
            canvas.Update(0.0);
        }
        void Click(const Point at)
        {
            Pointer(at, true, true, false);
            Pointer(at, false, false, true);
        }
        void Keys(const std::vector<TextInputEvent>& events)
        {
            const KeyboardCanvas entry{&canvas, &pointer, {}};
            static_cast<void>(keyboard.Process({&entry, 1}, {events, nullptr}));
            canvas.Update(0.0);
        }
    };

    // Press, leave, release outside, come back; a disabled button; slanted ends and an icon.
    void TestButton()
    {
        Screen screen;
        ButtonStyle style;
        style.frame = StateColors::Solid({0.2F, 0.2F, 0.2F, 1.0F});
        style.frame.hovered = {0.3F, 0.3F, 0.3F, 1.0F};
        style.frame.pressed = {0.1F, 0.1F, 0.1F, 1.0F};
        style.text.color = {1.0F, 0.0F, 0.0F, 1.0F};
        Visual2DNode& button = CreateButton(screen.canvas.Root(), {-100, 0, 200, 40}, L"Go", style, "Go");
        auto& look = *button.GetComponent<ButtonStyleComponent>();
        const Point inside = CenterOf(button), outside{inside.x + 400.0F, inside.y};
        screen.Pointer(inside, false, false, false);
        Check(look.PaintedState() == ControlState::Hovered, "The pointer over a button shows the hover look");
        screen.Pointer(inside, true, true, false);
        screen.Pointer(outside, true, false, false);
        Check(look.PaintedState() == ControlState::Pressed, "A held button keeps the pressed look outside it");
        screen.Pointer(outside, false, false, true);
        Check(CountType(screen.canvas.TakeActions(), ActionType::Clicked) == 0, "A release outside is not a click");
        screen.Pointer(inside, false, false, false);
        Check(look.PaintedState() == ControlState::Hovered && screen.canvas.TakeActions().empty(),
              "Coming back over it shows hover and reports nothing");
        screen.Click(inside);
        Check(CountType(screen.canvas.TakeActions(), ActionType::Clicked) == 1, "A press and release over it is a click");

        button.SetEnabled(false);
        screen.canvas.Update(0.0);
        screen.Click(inside);
        Check(look.PaintedState() == ControlState::Disabled && CountType(screen.canvas.TakeActions(), ActionType::Clicked) == 0,
              "A disabled button shows its look and takes no click");
        button.SetEnabled(true);

        ButtonStyle slanted = style;
        slanted.slant = 14.0F;
        slanted.icon = ImageHandle{3};
        Visual2DNode& primary = CreateButton(screen.canvas.Root(), {-100, -100, 160, 40}, L"Apply", slanted, "Primary");
        std::size_t parts = 0;
        for (const auto& child : primary.Children())
            parts += child->Name().starts_with("Button.") ? 1 : 0;
        Check(parts == 5, "A slanted button with an icon has a fill, two ends, the icon and its shown text");
        // The text draws above the slanted fill: the node's own text draws under its children, so a child shows it.
        screen.canvas.Update(0.0);
        const auto packets = screen.canvas.BuildDrawList();
        std::size_t lastFill = 0, shownText = 0;
        bool hiddenOwnText = false;
        for (std::size_t index = 0; index < packets.size(); ++index)
        {
            const DrawPacket& packet = packets[index];
            const auto* text = std::get_if<TextPacket>(&packet.content);
            if (text == nullptr)
            {
                lastFill = packet.color.alpha > 0.0F ? index : lastFill;
                continue;
            }
            if (text->text->value != L"Apply")
                continue;
            if (packet.color.alpha > 0.0F)
                shownText = index;
            else
                hiddenOwnText = true;
        }
        Check(shownText > lastFill && hiddenOwnText, "A slanted button's text draws after (above) its fill and ends");
        Visual2DNode& unsized = CreateButton(screen.canvas.Root(), {}, L"Later", slanted, "Unsized");
        Check(unsized.Children().empty(), "A button without a size builds no parts yet");
        unsized.SetSize({120, 36});
        screen.canvas.Update(0.0);
        Check(unsized.Children().size() == 5, "Its parts come once it has a size");
        primary.GetComponent<TextVisualComponent>()->SetText(L"적용");
        screen.canvas.Update(0.0);
        Check(primary.GetComponent<TextVisualComponent>()->Text() == L"적용", "A button takes a new text");
    }

    void TestSwitch()
    {
        Screen screen;
        Visual2DNode& node = CreateSwitch(screen.canvas.Root(), {0, 0, 40, 24});
        auto& toggle = *node.GetComponent<SwitchComponent>();
        screen.Click(CenterOf(node));
        auto actions = screen.canvas.TakeActions();
        Check(toggle.IsOn() && actions.size() == 1 && actions.front().Type() == ActionType::ValueCommitted &&
                  actions.front().Value() == 1.0F,
              "A click turns the switch on and reports it");
        screen.Click(CenterOf(node));
        actions = screen.canvas.TakeActions();
        Check(!toggle.IsOn() && actions.size() == 1 && actions.front().Value() == 0.0F, "A second click turns it off");
        toggle.SetOn(true);
        Check(toggle.IsOn() && screen.canvas.TakeActions().empty(), "SetOn reports nothing");
        node.SetEnabled(false);
        screen.Click(CenterOf(node));
        Check(toggle.IsOn() && screen.canvas.TakeActions().empty(), "A disabled switch takes no click");
    }

    void TestTabs()
    {
        Screen screen;
        TabStyle style;
        style.gap = 8.0F;
        Visual2DNode& node = CreateTabGroup(screen.canvas.Root(), {0, 0, 100, 28},
                                            {{L"A", 40.0F}, {L"B", 40.0F}, {L"C", 40.0F}, {L"D", 40.0F}}, style);
        auto& tabs = *node.GetComponent<TabGroupComponent>();
        tabs.SetChosen(0);
        screen.canvas.Update(0.0);
        Visual2DNode* second = tabs.TabNode(1);
        Check(second != nullptr, "The group has its tabs");
        if (second == nullptr)
            return;
        screen.Click(CenterOf(*second));
        auto actions = screen.canvas.TakeActions();
        Check(tabs.Chosen() == 1u && actions.size() == 1 && actions.front().SelectedIndex() == 1u,
              "A click on another tab chooses it and reports it");
        screen.Click(CenterOf(*tabs.TabNode(1)));
        Check(screen.canvas.TakeActions().empty(), "A click on the chosen tab reports nothing");

        auto& view = *node.GetComponent<ScrollViewComponent>();
        Check(view.IsScrollable() && view.MaximumOffset() == 4 * 40.0F + 3 * 8.0F - 100.0F,
              "Tabs past the group's width scroll");
        screen.Pointer(CenterOf(node), false, false, false, -1.0F);
        Check(view.Offset() > 0.0F, "The wheel over the tabs scrolls them");

        tabs.SetTabs({{L"A", 30.0F}, {L"B", 30.0F}});
        screen.canvas.Update(0.0);
        Check(tabs.Chosen() == 1u && !view.IsScrollable() && tabs.TabNode(2) == nullptr,
              "Fewer tabs keep a chosen tab that still exists and stop scrolling");
        tabs.SetTabs({{L"A", 30.0F}});
        Check(!tabs.Chosen().has_value(), "A chosen tab that no longer exists is no longer chosen");
    }

    void TestSlider()
    {
        Screen screen;
        SliderStyle style;
        style.valueWidth = 48.0F;
        style.valueSuffix = L"%";
        Visual2DNode& node = CreateSlider(screen.canvas.Root(), {0, 0, 156, 30}, {0.0F, 100.0F, 10.0F}, 50.0F, style);
        auto& slider = *node.GetComponent<SliderComponent>();
        screen.canvas.Update(0.0);
        Visual2DNode* value = nullptr;
        for (const auto& child : node.Children())
            value = child->Name() == "Slider.Value" ? child.get() : value;
        Check(value != nullptr && value->GetComponent<TextVisualComponent>()->Text() == L"50%",
              "The value is written after the track");
        // The track is 100 wide (156 - 8 - 48) with a 10 wide knob: x = 5 + 0.9 * value.
        const Rect track = node.BoundsInCanvas();
        const auto at = [&](const float x) { return Point{track.x + x, track.y + 15.0F}; };
        screen.Pointer(at(5.0F), true, true, false);
        screen.Pointer(at(32.0F), true, false, false);
        screen.Pointer(at(68.0F), true, false, false);
        auto actions = screen.canvas.TakeActions();
        Check(slider.IsDragging() && slider.Value() == 70.0F && CountType(actions, ActionType::ValueChanged) == 3 &&
                  CountType(actions, ActionType::ValueCommitted) == 0,
              "A drag reports each new value, rounded to the step, and commits nothing yet");
        screen.Pointer(at(300.0F), true, false, false);
        Check(slider.Value() == 100.0F, "A drag past the end stops at the range's end");
        screen.Pointer(at(-200.0F), true, false, false);
        Check(slider.Value() == 0.0F, "A drag past the start stops at its start");
        screen.Pointer(at(-200.0F), false, false, true);
        actions = screen.canvas.TakeActions();
        Check(!slider.IsDragging() && CountType(actions, ActionType::ValueCommitted) == 1 && actions.back().Value() == 0.0F,
              "The release commits once");
        Check(screen.canvas.TakeActions().empty(), "Nothing more comes after the release");
        screen.Pointer(at(140.0F), true, true, false);
        Check(slider.Value() == 0.0F && !slider.IsDragging(), "A press on the value after the track does nothing");
        screen.Pointer(at(140.0F), false, false, true);

        static_cast<void>(screen.canvas.TakeActions());
        screen.Pointer(at(50.0F), true, true, false);
        screen.Pointer(at(77.0F), true, false, false);
        screen.pointer.Reset(screen.canvas);
        screen.canvas.Update(0.0);
        actions = screen.canvas.TakeActions();
        Check(slider.Value() == 0.0F && !slider.IsDragging() && CountType(actions, ActionType::ValueCommitted) == 0,
              "A drag cut off (the window lost the pointer) puts the value back and commits nothing");
        slider.SetValue(33.0F);
        Check(slider.Value() == 30.0F && screen.canvas.TakeActions().empty(), "SetValue rounds to the step silently");

        // A range that is no whole number of steps still reaches its end.
        slider.SetRange({0.0F, 10.0F, 3.0F});
        slider.SetValue(10.0F);
        const bool end = slider.Value() == 10.0F;
        slider.SetValue(8.0F);
        Check(end && slider.Value() == 9.0F, "The ends are reachable; inside, values round to the step");
        slider.SetRange({0.0F, 100.0F, 10.0F});

        // Hiding a parent ends the drag of a slider inside it at once.
        Visual2DNode& panel = CreatePanel(screen.canvas.Root(), {0, 100, 200, 40}, "Panel");
        Visual2DNode& inner = CreateSlider(panel, {0, 0, 156, 30}, {0.0F, 100.0F, 10.0F}, 20.0F, style);
        auto& innerSlider = *inner.GetComponent<SliderComponent>();
        const Rect innerTrack = inner.BoundsInCanvas();
        static_cast<void>(screen.canvas.TakeActions());
        screen.Pointer({innerTrack.x + 23.0F, innerTrack.y + 15.0F}, true, true, false);
        screen.Pointer({innerTrack.x + 86.0F, innerTrack.y + 15.0F}, true, false, false);
        panel.SetVisible(false);
        Visual2DNode* innerValue = nullptr;
        for (const auto& child : inner.Children())
            innerValue = child->Name() == "Slider.Value" ? child.get() : innerValue;
        const bool shownBack = innerValue != nullptr && innerValue->GetComponent<TextVisualComponent>()->Text() == L"20%";
        const bool back = innerSlider.Value() == 20.0F && !innerSlider.IsDragging() && shownBack;
        screen.Pointer({innerTrack.x + 86.0F, innerTrack.y + 15.0F}, false, false, true);
        Check(back && CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "Hiding a parent puts a dragged value back at once and nothing is committed");
        panel.SetVisible(true);
        screen.Pointer({innerTrack.x + 23.0F, innerTrack.y + 15.0F}, true, true, false);
        screen.Pointer({innerTrack.x + 86.0F, innerTrack.y + 15.0F}, true, false, false);
        screen.canvas.Root().EndPresses();
        Check(innerSlider.Value() == 20.0F && !innerSlider.IsDragging(), "EndPresses ends every drag below it");
        screen.Pointer({innerTrack.x + 86.0F, innerTrack.y + 15.0F}, false, false, true);
        static_cast<void>(screen.canvas.TakeActions());
    }

    // A number field that a drag changes: below the threshold a press is a click; past it the number follows.
    void TestNumberScrub()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {0, 0, 120, 30}, {}, {}, "Offset");
        auto& field = *node.GetComponent<TextFieldComponent>();
        field.SetScrub(NumberScrub{1.0, -50, 50, 4.0F});
        field.SetText(L"10");
        const Point start = CenterOf(node);
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x + 3.0F, start.y}, true, false, false);
        screen.Pointer({start.x + 3.0F, start.y}, false, false, true);
        Check(field.Text() == L"10" && field.HasKeyboardFocus() && screen.canvas.TakeActions().size() <= 1,
              "A press that hardly moves is a click: the field takes the focus for typing");
        screen.Keys({TextInputEvent{TextInputEvent::EditKey{0x24, false, true, false}}});
        screen.keyboard.Blur();
        static_cast<void>(screen.canvas.TakeActions());

        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x + 20.0F, start.y}, true, false, false);
        Check(field.IsScrubbing() && field.Text() == L"30", "A drag right raises the number a unit per Canvas unit");
        screen.Pointer({start.x + 200.0F, start.y}, true, false, false);
        Check(field.Text() == L"50", "The number stops at the range's end");
        screen.Pointer({start.x + 200.0F, start.y}, false, false, true);
        auto actions = screen.canvas.TakeActions();
        Check(CountType(actions, ActionType::ValueChanged) == 2 && CountType(actions, ActionType::ValueCommitted) == 1,
              "The drag reports its changes and commits once at the release");
        screen.Keys({});
        Check(!field.HasKeyboardFocus(), "After a drag the field gives up the focus");

        static_cast<void>(screen.canvas.TakeActions());
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x - 30.0F, start.y}, true, false, false);
        screen.pointer.Reset(screen.canvas);
        screen.canvas.Update(0.0);
        Check(field.Text() == L"50" && CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "A drag cut off puts the number back and commits nothing");

        // Escape in a drag: the number goes back, the focus goes, the release commits nothing, and the next focus
        // stays.
        constexpr std::uint16_t KeyEscape = 0x1B;
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x - 20.0F, start.y}, true, false, false);
        screen.Keys({TextInputEvent{TextInputEvent::EditKey{KeyEscape, false, false, false}}});
        const bool reverted = field.Text() == L"50" && !field.IsScrubbing() && !field.HasKeyboardFocus();
        screen.Pointer({start.x - 20.0F, start.y}, false, false, true);
        auto canceled = screen.canvas.TakeActions();
        Check(reverted && CountType(canceled, ActionType::ValueCommitted) == 0,
              "Escape in a drag puts the number back and the release commits nothing");
        screen.Click(start);
        screen.Keys({});
        Check(field.HasKeyboardFocus(), "The next click keeps the focus");

        // Hiding a parent in a drag puts the number back at once, before any Update.
        Visual2DNode& box = CreatePanel(screen.canvas.Root(), {0, 100, 200, 40}, "Box");
        Visual2DNode& inner = CreateTextField(box, {0, 0, 120, 30}, {}, {}, "Inner");
        auto& innerField = *inner.GetComponent<TextFieldComponent>();
        innerField.SetScrub(NumberScrub{1.0, -50, 50, 4.0F});
        innerField.SetText(L"5");
        const Point innerStart = CenterOf(inner);
        screen.Pointer(innerStart, true, true, false);
        screen.Pointer({innerStart.x + 20.0F, innerStart.y}, true, false, false);
        box.SetVisible(false);
        Check(innerField.Text() == L"5" && !innerField.IsScrubbing(), "Hiding a parent puts the number back at once");
        box.SetVisible(true);
        screen.Pointer({innerStart.x + 20.0F, innerStart.y}, false, false, true);
        Check(CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0, "and nothing is committed");

        // An integer far past float precision arrives whole.
        innerField.SetScrub(NumberScrub{1000000.0, 0, 4000000000, 4.0F});
        innerField.SetText(L"1");
        screen.Pointer(innerStart, true, true, false);
        screen.Pointer({innerStart.x + 30.0F, innerStart.y}, true, false, false);
        screen.Pointer({innerStart.x + 30.0F, innerStart.y}, false, false, true);
        const auto big = screen.canvas.TakeActions();
        const auto committed = std::ranges::find_if(big, [](const Action& action) {
            return action.Type() == ActionType::ValueCommitted;
        });
        Check(committed != big.end() && committed->Value() == 30000001.0,
              "A number field's value arrives as an exact integer");

        // ReleaseFocus: the field gives the focus up in the next keyboard turn.
        screen.Click(innerStart);
        screen.Keys({});
        const bool focused = innerField.HasKeyboardFocus();
        innerField.ReleaseFocus();
        screen.Keys({});
        Check(focused && !innerField.HasKeyboardFocus(), "ReleaseFocus gives the focus up in the next turn");

        // Enter keeps the focus by default; a form's number box gives it up after its TextSubmitted.
        constexpr std::uint16_t KeyReturn = 0x0D;
        const TextInputEvent enter{TextInputEvent::EditKey{KeyReturn, false, false, false}};
        screen.Click(start);
        screen.Keys({enter});
        Check(field.HasKeyboardFocus() && CountType(screen.canvas.TakeActions(), ActionType::TextSubmitted) == 1,
              "Enter submits and keeps typing by default");
        field.SetSubmitReleasesFocus(true);
        screen.Keys({enter});
        Check(!field.HasKeyboardFocus() && CountType(screen.canvas.TakeActions(), ActionType::TextSubmitted) == 1,
              "A field told so gives up the focus after Enter's TextSubmitted");
    }

    // Short stress: many drags and many tab rebuilds stay quick and leave nothing behind.
    void TestStress()
    {
        using Clock = std::chrono::steady_clock;
        Screen screen;
        Visual2DNode& node = CreateSlider(screen.canvas.Root(), {0, 0, 200, 30}, {0.0F, 100.0F, 1.0F}, 0.0F);
        const Rect track = node.BoundsInCanvas();
        const auto sliderStart = Clock::now();
        for (int round = 0; round < 10000; ++round)
        {
            const float x = track.x + static_cast<float>(round % 200);
            screen.Pointer({x, track.y + 15.0F}, true, round % 100 == 0, false);
        }
        screen.Pointer({track.x, track.y + 15.0F}, false, false, true);
        const double sliderMs = std::chrono::duration<double, std::milli>(Clock::now() - sliderStart).count();
        static_cast<void>(screen.canvas.TakeActions());

        Visual2DNode& group = CreateTabGroup(screen.canvas.Root(), {0, 100, 300, 28}, {});
        auto& tabs = *group.GetComponent<TabGroupComponent>();
        const auto tabStart = Clock::now();
        for (int round = 0; round < 1000; ++round)
            tabs.SetTabs(std::vector<Tab>(static_cast<std::size_t>(round % 20), Tab{L"Tab", 40.0F}));
        tabs.SetTabs({});
        const double tabMs = std::chrono::duration<double, std::milli>(Clock::now() - tabStart).count();
        Check(group.GetComponent<ScrollViewComponent>()->Content().Children().empty(), "Rebuilt tabs leave nothing behind");
        std::cout << "Button controls stress: 10,000 slider moves " << sliderMs << " ms, 1,000 tab rebuilds " << tabMs
                  << " ms" << std::endl;
    }
}

int TestVisual2DButtons()
{
    failures = 0;
    TestButton();
    TestSwitch();
    TestTabs();
    TestSlider();
    TestNumberScrub();
    TestStress();
    if (failures == 0)
        std::cout << "Visual2D buttons: button look, switch, tabs, slider, number drag and stress passed." << std::endl;
    return failures;
}

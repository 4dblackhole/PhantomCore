#include "Visual2DModalTests.h"
#include "../App/InputStateTestAccess.h"
#include "PhantomCore.h"

#include <algorithm>
#include <chrono>
#include <cmath>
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

    [[nodiscard]] std::size_t CountNodes(const Visual2DNode& node)
    {
        std::size_t count = 1;
        for (const auto& child : node.Children())
            count += CountNodes(*child);
        return count;
    }

    // Where a text first appears in the draw list (later is drawn above); the list's size when it is not there.
    [[nodiscard]] std::size_t DrawnAt(const std::vector<DrawPacket>& packets, const std::wstring_view text)
    {
        for (std::size_t index = 0; index < packets.size(); ++index)
        {
            const auto* packet = std::get_if<TextPacket>(&packets[index].content);
            if (packet != nullptr && packet->text->value == text)
                return index;
        }
        return packets.size();
    }

    constexpr std::uint16_t KeyEnter = 0x0D, KeyEscape = 0x1B;

    [[nodiscard]] InputState Pressed(const std::uint16_t key)
    {
        InputState input;
        InputStateTestAccess::KeyOf(input, key, true, 1);
        return input;
    }

    [[nodiscard]] bool Dismissed(const std::vector<Action>& actions, const Modal& dialog)
    {
        return std::ranges::any_of(actions, [&dialog](const Action& action) { return dialog.WasDismissed(action); });
    }

    struct Screen
    {
        Visual2DCanvas canvas{Size{1280.0F, 720.0F}, CanvasScaleMode::Fixed};
        Visual2DInputRouter pointer;
        Visual2DKeyboardRouter keyboard;

        void Pointer(const Point at, const bool down, const bool pressed, const bool released)
        {
            PointerInput input;
            input.position = at;
            input.leftButtonDown = down;
            input.leftButtonPressed = pressed;
            input.leftButtonReleased = released;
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
    };

    void TestOpenAndScrim()
    {
        Screen screen;
        Visual2DNode& behind = CreateButton(screen.canvas.Root(), {-600, -340, 100, 40}, L"Behind", "Behind");
        Modal dialog(screen.canvas, {}, "Dialog");
        dialog.SetPanelSize({400, 200});
        Check(!dialog.IsOpen() && dialog.Scrim().Name() == "Dialog.Overlay" && dialog.Panel().Name() == "Dialog.Panel",
              "A dialog starts closed with its scrim and panel");
        dialog.Open();
        const Rect panel = dialog.Panel().BoundsInCanvas();
        Check(dialog.Scrim().IsVisible() && std::abs(panel.x + 200.0F) < 0.01F && std::abs(panel.y + 100.0F) < 0.01F,
              "An open dialog's panel is centred on the Canvas");
        screen.Click(CenterOf(behind));
        Check(screen.canvas.TakeActions().empty(), "A press on the scrim does nothing and reaches nothing behind it");
        dialog.Close();
        Check(!dialog.Scrim().IsVisible(), "A closed dialog's scrim is hidden");
        screen.Click(CenterOf(behind));
        Check(std::ranges::count_if(screen.canvas.TakeActions(), [](const Action& action) {
                  return action.Type() == ActionType::Clicked;
              }) == 1,
              "A closed dialog lets presses through");

        // A dialog scales only when it does not fit: 600 and 480 wide panels stay whole on a 4:3 Canvas.
        Visual2DCanvas narrow{Size{960.0F, 720.0F}, CanvasScaleMode::Fixed};
        Modal collection(narrow, {}, "Collection");
        collection.SetPanelSize({600, 400});
        Modal alert(narrow, {}, "Alert");
        alert.SetPanelSize({480, 200});
        Check(collection.Scale() == 1.0F && alert.Scale() == 1.0F, "Panels that fit a 4:3 Canvas keep their size");
        Visual2DCanvas tiny{Size{400.0F, 720.0F}, CanvasScaleMode::Fixed};
        Modal small(tiny, {}, "Small");
        small.SetPanelSize({800, 300});
        small.Open();
        const Rect scaled = small.Panel().BoundsInCanvas();
        Check(std::abs(small.Scale() - 0.5F) < 0.001F && std::abs(scaled.width - 400.0F) < 0.5F &&
                  std::abs(scaled.x + 200.0F) < 0.5F,
              "A Canvas narrower than the panel scales it down and keeps it centred");
        Visual2DCanvas flat{Size{1280.0F, 360.0F}, CanvasScaleMode::Fixed};
        Modal tall(flat, {}, "Tall");
        tall.SetPanelSize({400, 720});
        Check(std::abs(tall.Scale() - 0.5F) < 0.001F, "A panel taller than the Canvas scales down too");
        Visual2DCanvas roomy{Size{1280.0F, 720.0F}, CanvasScaleMode::Fixed};
        Modal kept(roomy, ModalStyle{{}, 40.0F, 0.1F}, "Kept");
        kept.SetPanelSize({1240, 300});
        Check(std::abs(kept.Scale() - 1200.0F / 1240.0F) < 0.001F, "The margin is room the panel does not take");
    }

    // A resized Canvas places an open dialog again: centred and scaled for the new size.
    void TestResize()
    {
        Visual2DCanvas canvas{Size{1280.0F, 720.0F}, CanvasScaleMode::Fixed};
        Modal dialog(canvas, {}, "Dialog");
        dialog.SetPanelSize({600, 300});
        dialog.Open();
        canvas.SetFixedLogicalSize({500.0F, 720.0F});
        const Rect panel = dialog.Panel().BoundsInCanvas(), scrim = dialog.Scrim().BoundsInCanvas();
        Check(std::abs(dialog.Scale() - 500.0F / 600.0F) < 0.001F && std::abs(panel.x + 250.0F) < 0.5F &&
                  std::abs(panel.width - 500.0F) < 0.5F,
              "A resize scales and centres the dialog again");
        Check(std::abs(scrim.width - 500.0F) < 0.5F && std::abs(scrim.x + 250.0F) < 0.5F,
              "A resize spreads the scrim over the new Canvas");
        canvas.SetFixedLogicalSize({1280.0F, 720.0F});
        Check(dialog.Scale() == 1.0F && std::abs(dialog.Panel().BoundsInCanvas().x + 300.0F) < 0.5F,
              "and back at full size");
    }

    // Enter and Escape choose the dialog's named buttons when no focused field took them, only while it holds the
    // keyboard.
    void TestKeys()
    {
        Screen screen;
        Modal dialog(screen.canvas, {}, "Dialog");
        dialog.SetPanelSize({600, 300});
        Visual2DNode& ok = CreateButton(dialog.Panel(), {400, 20, 100, 40}, L"OK", "OK");
        Visual2DNode& cancel = CreateButton(dialog.Panel(), {280, 20, 100, 40}, L"Cancel", "Cancel");
        Visual2DNode& field = CreateTextField(dialog.Panel(), {10, 200, 200, 30}, {}, {}, "Field");
        Visual2DNode& box = CreateDropdown(dialog.Panel(), {10, 120, 200, 30}, {L"A", L"B"}, {}, "Box");
        dialog.SetKeyButtons(ok.Id(), cancel.Id());
        const KeyboardResult free{};
        Check(!dialog.KeyChoice(Pressed(KeyEnter), free).has_value(), "A closed dialog takes no key");
        dialog.Open();
        screen.Pointer({0.0F, 0.0F}, false, false, false);
        Check(dialog.KeyChoice(Pressed(KeyEnter), free) == ok.Id(), "Enter chooses the Enter button");
        Check(dialog.KeyChoice(Pressed(KeyEscape), free) == cancel.Id(), "Escape chooses the Escape button");
        Check(!dialog.KeyChoice(Pressed('A'), free).has_value(), "Other keys choose nothing");

        // A focused field reports its own submit and cancel; after a press outside it the dialog takes the keys.
        screen.Click(CenterOf(field));
        const KeyboardResult captured{field.GetComponent<TextFieldComponent>()->HasKeyboardFocus()};
        Check(captured.captured && !dialog.KeyChoice(Pressed(KeyEnter), captured).has_value(),
              "A key a focused field takes is not the dialog's");
        screen.Click(CenterOf(ok));
        static_cast<void>(screen.canvas.TakeActions());
        Check(!screen.keyboard.HasFocus() && dialog.KeyChoice(Pressed(KeyEscape), free) == cancel.Id(),
              "With the field left (a click on a button) Escape still cancels");

        // An open list holds the keyboard; the dialog's keys wait.
        screen.Click(CenterOf(box));
        Check(!dialog.KeyChoice(Pressed(KeyEscape), free).has_value(), "A list above the dialog keeps the keys");
        screen.canvas.Overlays().CloseTier(OverlayTier::Popup);

        // An alert over the dialog takes the keys; closing it gives them back.
        Modal alert(screen.canvas, {}, "Alert");
        alert.SetPanelSize({300, 100});
        Visual2DNode& alertOk = CreateButton(alert.Panel(), {100, 30, 100, 40}, L"Got it", "Alert.OK");
        alert.SetKeyButtons(alertOk.Id(), alertOk.Id());
        alert.Open();
        Check(alert.KeyChoice(Pressed(KeyEnter), free) == alertOk.Id() &&
                  !dialog.KeyChoice(Pressed(KeyEnter), free).has_value(),
              "Only the topmost dialog answers a key");
        alert.Close();
        Check(dialog.KeyChoice(Pressed(KeyEnter), free) == ok.Id(), "The dialog below answers again");
        ok.SetEnabled(false);
        Check(!dialog.KeyChoice(Pressed(KeyEnter), free).has_value(), "A disabled button is not chosen");
        ok.SetEnabled(true);
        ok.SetVisible(false);
        Check(!dialog.KeyChoice(Pressed(KeyEnter), free).has_value(), "A hidden button is not chosen");
        ok.SetVisible(true);
        dialog.SetKeyButtons(std::nullopt, cancel.Id());
        ok.SetEnabled(true);
        Check(!dialog.KeyChoice(Pressed(KeyEnter), free).has_value(), "A key without a button chooses nothing");
    }

    void TestOrder()
    {
        Screen screen;
        Modal dialog(screen.canvas, {}, "Dialog");
        dialog.SetPanelSize({600, 300});
        static_cast<void>(CreateLabel(dialog.Panel(), {10, 260, 200, 30}, L"Dialog text", "Title"));
        Visual2DNode& box = CreateDropdown(dialog.Panel(), {10, 200, 200, 30}, {L"Item one", L"Item two"}, {}, "Box");
        Visual2DNode& hinted = CreateButton(dialog.Panel(), {300, 200, 100, 30}, L"Hinted", "Hinted");
        dialog.Open();
        Tooltip tip(screen.canvas, {});
        TooltipContent hint;
        hint.label = L"Hint text";
        tip.Set(hinted, hint);
        PointerInput rest;
        rest.position = CenterOf(hinted);
        rest.elapsedSeconds = 1.0;
        screen.pointer.Process(screen.canvas, rest);
        tip.Update(InputState{}, screen.pointer);
        // The hint stays while its Update is not called; the list would take the pointer.
        screen.Click(CenterOf(box));
        screen.canvas.Update(0.0);
        const auto packets = screen.canvas.BuildDrawList();
        const std::size_t dialogAt = DrawnAt(packets, L"Dialog text"), listAt = DrawnAt(packets, L"Item two");
        const std::size_t hintAt = DrawnAt(packets, L"Hint text");
        Check(dialogAt < listAt && listAt < hintAt && hintAt < packets.size(),
              "A dialog is under a list opened from it, which is under a hint");

        // An alert opened over the dialog sits above it; closing it leaves the dialog open below.
        tip.Hide();
        screen.canvas.Overlays().CloseTier(OverlayTier::Popup);
        Modal alert(screen.canvas, {}, "Alert");
        alert.SetPanelSize({300, 100});
        Visual2DNode& ok = CreateButton(alert.Panel(), {100, 30, 100, 40}, L"OK", "OK");
        alert.Open();
        screen.Pointer(CenterOf(ok), false, false, false);
        Check(alert.IsOpen() && dialog.IsOpen() && screen.pointer.HoveredNode() == ok.Id(),
              "An alert opened over a dialog is on top of it");
        alert.Close();
        screen.Pointer(CenterOf(box), false, false, false);
        Check(dialog.IsOpen() && screen.pointer.HoveredNode() == box.Id(), "Closing the alert leaves the dialog");
        dialog.Open();
        alert.Open();
        dialog.Open();
        screen.Pointer({0.0F, 0.0F}, false, false, false);
        const auto hovered = screen.pointer.HoveredNode();
        const Visual2DNode* top = hovered.has_value() ? screen.canvas.FindNode(*hovered) : nullptr;
        bool inDialog = false;
        for (const Visual2DNode* at = top; at != nullptr; at = at->Parent())
            inDialog = inDialog || at->Id() == dialog.Scrim().Id();
        Check(inDialog, "Opening a dialog again brings it to the top");
    }

    void TestClosingCleansUp()
    {
        Screen screen;
        Visual2DNode& outside = CreateTextField(screen.canvas.Root(), {-600, 300, 200, 30}, {}, {}, "Outside");
        Modal dialog(screen.canvas, {}, "Dialog");
        dialog.SetPanelSize({600, 300});
        Visual2DNode& box = CreateDropdown(dialog.Panel(), {10, 200, 200, 30}, {L"A", L"B"}, {}, "Box");
        Visual2DNode& field = CreateTextField(dialog.Panel(), {10, 100, 200, 30}, {}, {}, "Field");
        Visual2DNode& slider = CreateSlider(dialog.Panel(), {300, 100, 200, 30}, {0.0F, 100.0F, 1.0F}, 10.0F, {});
        dialog.Open();
        Check(!screen.keyboard.Focus(screen.canvas, outside.Id(), nullptr), "The keyboard stays inside an open dialog");
        const auto& overlays = screen.canvas.Overlays();
        Check(overlays.KeyboardHeldBy(OverlayTier::Modal) && !overlays.KeyboardHeldBy(OverlayTier::Popup),
              "A dialog holds the keyboard as a dialog, not as a list");
        screen.Click(CenterOf(field));
        Check(field.GetComponent<TextFieldComponent>()->HasKeyboardFocus(),
              "A field inside the dialog takes the focus");
        screen.Click(CenterOf(box));
        auto& dropdown = *box.GetComponent<DropdownComponent>();
        Check(dropdown.IsOpen(), "A drop-down inside the dialog opens");
        Check(screen.canvas.Overlays().KeyboardHeldBy(OverlayTier::Popup), "An open list holds the keyboard");
        dialog.Close();
        Check(!dropdown.IsOpen(), "Closing the dialog closes its list at once");
        screen.Pointer({0.0F, -300.0F}, false, false, false);
        Check(!dropdown.IsOpen() && !screen.keyboard.HasFocus(), "and ends its focus");

        dialog.Open();
        const Rect track = slider.BoundsInCanvas();
        auto& value = *slider.GetComponent<SliderComponent>();
        screen.Pointer({track.x + 20.0F, track.y + 15.0F}, true, true, false);
        screen.Pointer({track.x + 150.0F, track.y + 15.0F}, true, false, false);
        dialog.Close();
        Check(value.Value() == 10.0F && !value.IsDragging(), "Closing the dialog ends a drag in it and puts it back");
        screen.Pointer({track.x + 150.0F, track.y + 15.0F}, false, false, true);

        dialog.Open();
        static_cast<void>(screen.canvas.TakeActions());
        screen.canvas.Overlays().CloseAll();
        Check(!dialog.IsOpen() && !dialog.Scrim().IsVisible() && dialog.Panel().Children().size() == 3,
              "Closing every overlay hides a dialog (its scrim too) and keeps it");
        Check(Dismissed(screen.canvas.TakeActions(), dialog), "and tells its owner the layer closed it");
        screen.canvas.Overlays().CloseAll();
        Check(!Dismissed(screen.canvas.TakeActions(), dialog), "A closed dialog is not dismissed again");
        dialog.Open();
        Check(dialog.IsOpen() && dialog.Scrim().IsVisible(), "and it opens again");
        screen.canvas.Overlays().CloseTier(OverlayTier::Modal);
        Check(!dialog.Scrim().IsVisible() && Dismissed(screen.canvas.TakeActions(), dialog),
              "Closing the dialog tier hides and dismisses it the same way");
        dialog.Open();
        static_cast<void>(screen.canvas.TakeActions());
        dialog.Close();
        Check(!Dismissed(screen.canvas.TakeActions(), dialog), "Its own Close reports nothing");
    }

    // The layer looks owners up again after a removal: a list whose drop-down left the tree closes, and an owner
    // removed and its id reused by nothing leaves no stale pointer behind.
    void TestOwnerRemoval()
    {
        Screen screen;
        Visual2DNode& holder = screen.canvas.Root().CreateChild("Holder");
        Visual2DNode& box = CreateDropdown(holder, {-100, 0, 200, 30}, {L"A", L"B"}, {}, "Box");
        screen.Click(CenterOf(box));
        Check(screen.canvas.Overlays().OpenCount() == 1, "A drop-down list opens");
        screen.canvas.Update(0.0);
        static_cast<void>(screen.canvas.Root().RemoveChild(holder.Id()));
        screen.canvas.Update(0.0);
        Check(screen.canvas.Overlays().OpenCount() == 0, "Its list closes when the drop-down leaves the tree");
        for (int round = 0; round < 100; ++round)
            screen.canvas.Update(0.0);
        Check(screen.canvas.Overlays().OpenCount() == 0, "and nothing comes back");
    }

    // Short stress: a dialog opened and closed ten thousand times leaves no node behind.
    void TestStress()
    {
        using Clock = std::chrono::steady_clock;
        Screen screen;
        Modal dialog(screen.canvas, {}, "Dialog");
        dialog.SetPanelSize({400, 200});
        static_cast<void>(CreateButton(dialog.Panel(), {10, 10, 100, 40}, L"OK", "OK"));
        const std::size_t before = CountNodes(screen.canvas.Root());
        const auto start = Clock::now();
        for (int round = 0; round < 10000; ++round)
        {
            dialog.Open();
            dialog.Close();
            screen.canvas.Update(0.0);
        }
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        Check(CountNodes(screen.canvas.Root()) == before && !dialog.IsOpen(), "Open and close leave nothing behind");
        std::cout << "Modal stress: 10,000 open/close " << ms << " ms" << std::endl;

        // A large tree with a list open from its far end: the layer does not search the tree every frame.
        Visual2DNode& wide = screen.canvas.Root().CreateChild("Wide");
        for (int index = 0; index < 2000; ++index)
            static_cast<void>(wide.CreateChild("Leaf"));
        Visual2DNode& box = CreateDropdown(wide, {-100, 0, 200, 30}, {L"A", L"B"}, {}, "Box");
        screen.Click(CenterOf(box));
        dialog.Open();
        const auto frames = Clock::now();
        for (int round = 0; round < 10000; ++round)
            screen.canvas.Update(0.0);
        const double frameMs = std::chrono::duration<double, std::milli>(Clock::now() - frames).count();
        Check(box.GetComponent<DropdownComponent>()->IsOpen() && dialog.IsOpen(), "An idle layer keeps its content");
        std::cout << "Overlay update stress: 10,000 frames over 2,000 more nodes " << frameMs << " ms" << std::endl;
    }
}

int TestVisual2DModal()
{
    failures = 0;
    TestOpenAndScrim();
    TestResize();
    TestKeys();
    TestOrder();
    TestClosingCleansUp();
    TestOwnerRemoval();
    TestStress();
    if (failures == 0)
        std::cout << "Visual2D modal: scrim, centring, fit scale, resize, keys, order, stacking, clean close, "
                     "dismiss, owner removal and stress passed."
                  << std::endl;
    return failures;
}

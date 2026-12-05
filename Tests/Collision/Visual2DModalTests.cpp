#include "Visual2DModalTests.h"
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

        Visual2DCanvas narrow{Size{960.0F, 720.0F}, CanvasScaleMode::Fixed};
        Modal small(narrow, {}, "Small");
        small.SetPanelSize({800, 300});
        small.Open();
        const Rect scaled = small.Panel().BoundsInCanvas();
        Check(std::abs(small.Scale() - 0.75F) < 0.001F && std::abs(scaled.width - 600.0F) < 0.5F &&
                  std::abs(scaled.x + 300.0F) < 0.5F,
              "A narrower Canvas scales the dialog down and keeps it centred");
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
        screen.Click(CenterOf(box));
        Tooltip tip(screen.canvas, {});
        TooltipContent hint;
        hint.label = L"Hint text";
        tip.Set(hinted, hint);
        tip.Update(1.0, InputState{}, hinted.Id());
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
        screen.canvas.Update(0.0);
        screen.Pointer({0.0F, -300.0F}, false, false, false);
        Check(!dropdown.IsOpen() && !screen.keyboard.HasFocus(),
              "Closing the dialog closes its list and ends its focus");

        dialog.Open();
        const Rect track = slider.BoundsInCanvas();
        auto& value = *slider.GetComponent<SliderComponent>();
        screen.Pointer({track.x + 20.0F, track.y + 15.0F}, true, true, false);
        screen.Pointer({track.x + 150.0F, track.y + 15.0F}, true, false, false);
        dialog.Close();
        Check(value.Value() == 10.0F && !value.IsDragging(), "Closing the dialog ends a drag in it and puts it back");
        screen.Pointer({track.x + 150.0F, track.y + 15.0F}, false, false, true);

        dialog.Open();
        screen.canvas.Overlays().CloseAll();
        Check(!dialog.IsOpen() && dialog.Panel().Children().size() == 3,
              "Closing every overlay hides a dialog and keeps it");
        dialog.Open();
        Check(dialog.IsOpen(), "and it opens again");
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
    }
}

int TestVisual2DModal()
{
    failures = 0;
    TestOpenAndScrim();
    TestOrder();
    TestClosingCleansUp();
    TestStress();
    if (failures == 0)
        std::cout << "Visual2D modal: scrim, centring, narrow scale, order, stacking, clean close and stress passed."
                  << std::endl;
    return failures;
}

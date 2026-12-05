#include "Visual2DControlsTests.h"
#include "PhantomCore.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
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

    [[nodiscard]] bool Near(const float left, const float right, const float tolerance = 0.01F) noexcept
    {
        return std::abs(left - right) <= tolerance;
    }

    // One pointer state of an Update.
    void Pointer(Visual2DInputRouter& router, Visual2DCanvas& canvas, const Point at, const bool down, const bool pressed,
                 const bool released, const float wheel = 0.0F)
    {
        PointerInput input;
        input.position = at;
        input.leftButtonDown = down;
        input.leftButtonPressed = pressed;
        input.leftButtonReleased = released;
        input.wheelDelta = wheel;
        router.Process(canvas, input);
        canvas.Update(0.0);
    }

    // A control the wheel changes, as a slider: it counts the turns and uses them.
    class WheelDial final : public Visual2DComponent
    {
    public:
        void OnPointerWheel(const PointerEvent& event, std::vector<Action>&) override { turns += event.WheelDelta().value_or(0.0F); }
        [[nodiscard]] bool UsesWheel() const noexcept override { return true; }
        float turns{};
    };

    [[nodiscard]] Point CenterOf(const Visual2DNode& node)
    {
        const Rect bounds = node.BoundsInCanvas();
        return {bounds.x + bounds.width * 0.5F, bounds.y + bounds.height * 0.5F};
    }

    [[nodiscard]] Visual2DNode* Child(Visual2DNode& node, const std::string_view name)
    {
        for (const auto& child : node.Children())
        {
            if (child->Name() == name)
                return child.get();
        }
        return nullptr;
    }

    void TestStylesAndFonts()
    {
        const TextFont latin{TextFontSource::System, L"Latin", {}};
        const TextFont cjk{TextFontSource::System, L"Cjk", {}};
        const TextFontSet fonts{latin, {{0x1100, 0x10FFFF, cjk}}};
        Check(fonts.For(L"Angel Dream") == latin && fonts.For(L"천사의 꿈") == cjk && fonts.For(L"Angel 夢") == cjk,
              "A font set picks one face for a whole text by its code points");
        Check(fonts.For(L"\U0001F600") == cjk && TextFontSet{latin, {}}.For(L"夢") == latin,
              "Supplementary code points count; without rules the base face is used");

        StateColors colors = StateColors::Solid({0.5F, 0.5F, 0.5F, 1.0F});
        colors.hovered = {1.0F, 0.0F, 0.0F, 1.0F};
        Check(colors.ColorFor(ControlState::Focused).red == 0.5F, "Without a focused colour, focus shows normal");
        colors.focused = Color{0.0F, 1.0F, 0.0F, 1.0F};
        Check(colors.ColorFor(ControlState::Focused).green == 1.0F && colors.Fixed(ControlState::Hovered).normal.red == 1.0F,
              "A focused colour shows while focused; Fixed paints every Sprite state one way");

        Visual2DCanvas canvas;
        Visual2DNode& node = canvas.Root().CreateChild("Control");
        Check(ControlStateOf(node) == ControlState::Normal && ControlStateOf(node, true) == ControlState::Focused,
              "A control's state follows its node and focus");
        node.SetEnabled(false);
        Check(ControlStateOf(node, true) == ControlState::Disabled, "Disabled wins over focus");
    }

    void TestScrollView()
    {
        Visual2DCanvas canvas;
        Visual2DNode& node = CreateScrollView(canvas.Root(), {0, 0, 200, 100});
        auto& view = *node.GetComponent<ScrollViewComponent>();
        Check(!view.IsScrollable() && view.Offset() == 0.0F, "An empty view does not scroll");
        view.SetContentLength(300);
        Check(view.MaximumOffset() == 200.0F && view.IsScrollable(), "The range is content minus viewport");
        Check(view.SetOffset(250) && view.Offset() == 200.0F && view.Content().Bounds().y == 200.0F,
              "The position stays in range and moves the content up");
        Check(!view.SetOffset(200), "An unchanged position reports no move");
        Check(view.ScrollToShow(20, 60) && view.Offset() == 20.0F && !view.ScrollToShow(30, 110),
              "Scrolling to show moves as little as possible");
        Check(view.ScrollToShow(250, 290) && view.Offset() == 190.0F, "A range past the end scrolls to its end");
        static_cast<void>(view.SetOffset(0));
        Check(view.ScrollToShow(50, 250) && view.Offset() == 150.0F,
              "A range longer than the view whose start shows scrolls to its end");
        Check(view.ScrollToShow(100, 300) && view.Offset() == 100.0F,
              "A range longer than the view whose start is hidden scrolls to its start");
        view.SetContentLength(80);
        Check(!view.IsScrollable() && view.Offset() == 0.0F, "Content that shrinks into view resets the position");
        view.SetContentLength(400);
        view.SetViewportLength(150.0F);
        Check(view.MaximumOffset() == 250.0F, "A viewport length of its own replaces the node's size");
        view.SetViewportLength(std::nullopt);
        static_cast<void>(view.SetOffset(300));
        node.SetSize({200, 250});
        canvas.Update(0.0);
        Check(view.Offset() == 150.0F && view.Content().NodeSize().height == 250.0F,
              "A taller view keeps the position in range and resizes its content");

        // The wheel over a row inside the content reaches the view.
        // The content has the view's size and moves up by the position (150), so local y 0 sits in view.
        Visual2DNode& row = CreateButton(view.Content(), {0, 0, 200, 40}, L"Row");
        Visual2DInputRouter router;
        const float before = view.Offset();
        view.SetWheelStep(10);
        Pointer(router, canvas, CenterOf(row), false, false, false, 1.0F);
        Check(view.Offset() == before - 10.0F, "A wheel turn over a row scrolls the view around it");
        view.SetContentLength(100);
        Pointer(router, canvas, CenterOf(node), false, false, false, -1.0F);
        Check(view.Offset() == 0.0F, "A view that cannot scroll ignores the wheel");

        Visual2DNode& across = CreateScrollView(canvas.Root(), {0, 300, 100, 40}, ScrollAxis::Horizontal, "Across");
        auto& horizontal = *across.GetComponent<ScrollViewComponent>();
        horizontal.SetContentLength(250);
        static_cast<void>(horizontal.SetOffset(60));
        Check(horizontal.MaximumOffset() == 150.0F && horizontal.Content().Bounds().x == -60.0F,
              "A horizontal view moves its content left");
        const auto& clip = horizontal.Content().ClipRect();
        Check(clip && clip->x == 60.0F && clip->width == 100.0F, "The content is clipped to the viewport");
        Visual2DNode& beside = CreateScrollbar(across, {0, -10, 100, 8});
        canvas.Update(0.0);
        Check(beside.GetComponent<ScrollbarComponent>()->IsShown() && !beside.ClipRect(),
              "A scrollbar beside the view is not cut by the content clip");
    }

    // The wheel goes up from the node under the pointer to the first node that uses it.
    void TestWheelBubbling()
    {
        Visual2DCanvas canvas;
        Visual2DInputRouter router;
        Visual2DNode& outerNode = CreateScrollView(canvas.Root(), {0, 0, 200, 200}, ScrollAxis::Vertical, "Outer");
        auto& outer = *outerNode.GetComponent<ScrollViewComponent>();
        outer.SetContentLength(600);
        outer.SetWheelStep(10);
        Visual2DNode& button = CreateButton(outer.Content(), {0, 160, 200, 40}, L"Button");
        Pointer(router, canvas, CenterOf(button), false, false, false, -1.0F);
        Check(outer.Offset() == 10.0F, "A wheel turn over a button inside a scroll view scrolls the view");

        Visual2DNode& dialNode = outer.Content().CreateChild("Dial");
        dialNode.SetBounds({0, 110, 200, 40});
        dialNode.AddComponent<RectangleCollider2DComponent>();
        auto& dial = dialNode.AddComponent<WheelDial>();
        Pointer(router, canvas, CenterOf(dialNode), false, false, false, -2.0F);
        Check(dial.turns == -2.0F && outer.Offset() == 10.0F, "A control that uses the wheel keeps it; the view stays");

        // A scroll view inside another keeps the turn while it can scroll, also at its end.
        Visual2DNode& innerNode = CreateScrollView(outer.Content(), {0, 20, 200, 80}, ScrollAxis::Vertical, "Inner");
        auto& inner = *innerNode.GetComponent<ScrollViewComponent>();
        inner.SetContentLength(200);
        inner.SetWheelStep(10);
        static_cast<void>(inner.SetOffset(inner.MaximumOffset()));
        canvas.Update(0.0);
        Pointer(router, canvas, CenterOf(innerNode), false, false, false, -1.0F);
        Check(inner.Offset() == 120.0F && outer.Offset() == 10.0F, "An inner view at its end does not pass the turn out");
        Pointer(router, canvas, CenterOf(innerNode), false, false, false, 1.0F);
        Check(inner.Offset() == 110.0F && outer.Offset() == 10.0F, "An inner view that can scroll takes the turn");
        inner.SetContentLength(50);
        Pointer(router, canvas, CenterOf(innerNode), false, false, false, -1.0F);
        Check(outer.Offset() == 20.0F, "An inner view whose content fits passes the turn to the outer view");

        // A pointer receiver uses the wheel only with a wheel handler.
        float received = 0.0F, plain = 0.0F;
        Visual2DNode& receiver = outer.Content().CreateChild("Receiver");
        receiver.SetBounds({0, 60, 200, 30});
        receiver.AddComponent<RectangleCollider2DComponent>();
        auto& receiving = receiver.AddComponent<PointerReceiverComponent>(
            [&plain](Visual2DNode&, const PointerEvent& event, std::vector<Action>&) { plain += event.WheelDelta().value_or(0.0F); });
        canvas.Update(0.0);
        const float beforeReceiver = outer.Offset();
        Pointer(router, canvas, CenterOf(receiver), false, false, false, -1.0F);
        Check(plain == -1.0F && outer.Offset() == beforeReceiver + 10.0F,
              "A receiver without a wheel handler sees the turn and lets it scroll the view");
        receiving.SetWheelHandler(
            [&received](Visual2DNode&, const PointerEvent& event, std::vector<Action>&) { received += event.WheelDelta().value_or(0.0F); });
        canvas.Update(0.0);
        Pointer(router, canvas, CenterOf(receiver), false, false, false, -1.0F);
        Check(received == -1.0F && plain == -1.0F && outer.Offset() == beforeReceiver + 10.0F,
              "A receiver with a wheel handler keeps the turn; the view stays");
    }

    // Drag-to-scroll on the view's blank area, off by default and ended however the press ends.
    void TestDragScroll()
    {
        Visual2DCanvas canvas;
        Visual2DInputRouter router;
        Visual2DNode& node = CreateScrollView(canvas.Root(), {0, 0, 200, 100});
        auto& view = *node.GetComponent<ScrollViewComponent>();
        view.SetContentLength(400);
        // The row sits at the content's bottom, below the blank spot the drags start from.
        Visual2DNode& button = CreateButton(view.Content(), {0, 0, 200, 40}, L"Row");
        const Point blank{100, 90};
        Pointer(router, canvas, blank, true, true, false);
        Pointer(router, canvas, {blank.x, blank.y + 30}, true, false, false);
        Pointer(router, canvas, {blank.x, blank.y + 30}, false, false, true);
        Check(view.Offset() == 0.0F, "Drag-to-scroll is off by default");
        view.SetDragScrolls(true);
        Pointer(router, canvas, blank, true, true, false);
        Pointer(router, canvas, {blank.x, blank.y + 30}, true, false, false);
        Check(view.IsDragging() && view.Offset() == 30.0F, "Dragging the blank area up carries the content up");
        Pointer(router, canvas, {blank.x + 300, blank.y + 40}, true, false, false);
        Check(view.Offset() == 40.0F, "The drag follows the pointer outside the view");
        Pointer(router, canvas, {blank.x, blank.y + 40}, false, false, true);
        Check(!view.IsDragging(), "Release ends the drag");
        Pointer(router, canvas, CenterOf(button), true, true, false);
        Pointer(router, canvas, {CenterOf(button).x, CenterOf(button).y + 20}, true, false, false);
        Pointer(router, canvas, {CenterOf(button).x, CenterOf(button).y + 20}, false, false, true);
        Check(view.Offset() == 40.0F, "A drag that starts on a control inside does not scroll");
        Pointer(router, canvas, blank, true, true, false);
        router.Reset(canvas);
        Pointer(router, canvas, {blank.x, blank.y + 30}, false, false, false);
        Check(!view.IsDragging() && view.Offset() == 40.0F, "The router's Reset ends the drag");
    }

    // A press that ends another way, a range that changes under a drag, the hover look after a wheel turn and a
    // hidden bar that stays still.
    void TestScrollbarEdges()
    {
        Visual2DCanvas canvas;
        Visual2DNode& node = CreateScrollView(canvas.Root(), {0, 0, 200, 100});
        auto& view = *node.GetComponent<ScrollViewComponent>();
        view.SetContentLength(300);
        view.SetWheelStep(10);
        ScrollbarStyle style;
        style.thumb.hovered = {1, 0, 0, 1};
        style.thumb.pressed = {0, 1, 0, 1};
        Visual2DNode& bar = CreateScrollbar(node, {188, 0, 12, 100}, style);
        auto& scrollbar = *bar.GetComponent<ScrollbarComponent>();
        canvas.Update(0.0);
        Visual2DNode* thumb = Child(bar, "Scrollbar.Thumb");
        if (thumb == nullptr)
        {
            Check(false, "The bar has its thumb");
            return;
        }
        const auto thumbColor = [&] { return thumb->GetComponent<SpriteVisualComponent>()->Style().normal; };
        Visual2DInputRouter router;
        const Point grab = CenterOf(*thumb);
        Pointer(router, canvas, grab, true, true, false);
        router.Reset(canvas);
        canvas.Update(0.0);
        Check(!scrollbar.IsDragging() && thumbColor().green < 1.0F, "The router's Reset ends a bar drag and its look");
        Pointer(router, canvas, {grab.x, grab.y - 50}, false, false, false);
        Check(view.Offset() == 0.0F, "After the Reset the pointer no longer moves the view");
        Pointer(router, canvas, grab, true, true, false);
        bar.SetVisible(false);
        Check(!scrollbar.IsDragging(), "Hiding the bar ends its drag");
        bar.SetVisible(true);
        router.Reset(canvas);

        // The range changes while the pointer holds the thumb still: the next Update puts the thumb back under it.
        Pointer(router, canvas, grab, true, true, false);
        const Point held{grab.x, grab.y - 30};
        Pointer(router, canvas, held, true, false, false);
        view.SetContentLength(900);
        canvas.Update(0.0);
        const Rect after = thumb->BoundsInCanvas();
        Check(held.y >= after.y && held.y <= after.y + after.height, "A thumb whose range changes mid-drag stays under the pointer");
        Pointer(router, canvas, held, false, false, true);
        static_cast<void>(view.SetOffset(0));
        canvas.Update(0.0);

        // A wheel turn moves the thumb away from a resting pointer: the hover look goes with it.
        const Point rest = CenterOf(*thumb);
        Pointer(router, canvas, rest, false, false, false);
        Check(thumbColor().red == 1.0F, "The thumb under the pointer has the hover look");
        Pointer(router, canvas, rest, false, false, false, -100.0F);
        Check(view.Offset() == view.MaximumOffset() && thumbColor().red < 1.0F,
              "A thumb that the wheel moved away loses the hover look");

        // A hidden bar does not lay itself out again until its view changes.
        view.SetContentLength(50);
        canvas.Update(0.0);
        Visual2DNode* rail = Child(bar, "Scrollbar.Rail");
        Check(!scrollbar.IsShown() && rail != nullptr && bar.RemoveChild(rail->Id()), "Content that fits hides the bar");
        canvas.Update(0.0);
        canvas.Update(0.0);
        Check(Child(bar, "Scrollbar.Rail") == nullptr, "A hidden bar stays still while its view does not change");
        view.SetContentLength(300);
        canvas.Update(0.0);
        Check(scrollbar.IsShown() && Child(bar, "Scrollbar.Rail") != nullptr, "Content that grows lays the bar out again");
    }

    void TestScrollbar()
    {
        Visual2DCanvas canvas;
        Visual2DNode& node = CreateScrollView(canvas.Root(), {0, 0, 200, 100});
        auto& view = *node.GetComponent<ScrollViewComponent>();
        Visual2DNode& bar = CreateScrollbar(node, {188, 0, 12, 100});
        auto& scrollbar = *bar.GetComponent<ScrollbarComponent>();
        canvas.Update(0.0);
        Check(!scrollbar.IsShown(), "Nothing to scroll hides the bar");
        view.SetContentLength(300);
        canvas.Update(0.0);
        Visual2DNode* thumb = Child(bar, "Scrollbar.Thumb");
        Check(scrollbar.IsShown() && thumb != nullptr && Near(thumb->NodeSize().height, 100.0F / 3.0F),
              "The thumb's length is the share of the content in view");
        Check(thumb != nullptr && Near(thumb->Bounds().y, 100.0F - 100.0F / 3.0F), "Position zero puts the thumb on top");

        if (thumb == nullptr)
            return;
        Visual2DInputRouter router;
        const Point grab = CenterOf(*thumb);
        Pointer(router, canvas, grab, true, true, false);
        Check(scrollbar.IsDragging() && view.Offset() == 0.0F, "Pressing the thumb keeps its grab point");
        Pointer(router, canvas, {grab.x + 300, grab.y - 400}, true, false, false);
        Check(view.Offset() == 200.0F, "A drag below and beside the strip still follows the pointer");
        Pointer(router, canvas, {grab.x + 300, grab.y - 400}, false, false, true);
        Check(!scrollbar.IsDragging() && view.Offset() == 200.0F, "Release outside the strip ends the drag in place");

        const Rect strip = bar.BoundsInCanvas();
        Pointer(router, canvas, {strip.x + 6, strip.y + strip.height - 2}, true, true, false);
        Check(Near(view.Offset(), 0.0F), "A press near the top of the rail brings the thumb's centre there");
        Pointer(router, canvas, {strip.x + 6, strip.y + strip.height * 0.5F}, true, false, false);
        Check(Near(view.Offset(), 100.0F, 0.5F), "After a rail press the thumb follows the pointer");
        view.SetContentLength(600);
        Pointer(router, canvas, {strip.x + 6, strip.y + strip.height * 0.5F - 10}, true, false, false);
        Check(view.Offset() <= view.MaximumOffset() && view.Offset() > 250.0F,
              "Content that grows during a drag keeps the drag in the new range");
        Pointer(router, canvas, {strip.x + 6, strip.y}, false, false, true);

        view.SetContentLength(50);
        canvas.Update(0.0);
        Check(!scrollbar.IsShown() && !scrollbar.IsDragging(), "Content that shrinks into view hides the bar");
        view.SetContentLength(500);
        canvas.Update(0.0);
        Check(scrollbar.IsShown(), "Content that grows again shows the bar again");

        Visual2DNode& across = CreateScrollView(canvas.Root(), {0, 300, 100, 40}, ScrollAxis::Horizontal, "Across");
        auto& horizontal = *across.GetComponent<ScrollViewComponent>();
        horizontal.SetContentLength(400);
        Visual2DNode& acrossBar = CreateScrollbar(across, {0, 0, 100, 8});
        canvas.Update(0.0);
        const Rect acrossStrip = acrossBar.BoundsInCanvas();
        Pointer(router, canvas, {acrossStrip.x + acrossStrip.width - 1, acrossStrip.y + 4}, true, true, false);
        Pointer(router, canvas, {acrossStrip.x + acrossStrip.width - 1, acrossStrip.y + 4}, false, false, true);
        Check(horizontal.Offset() == 300.0F, "A horizontal rail press at the right end scrolls to the end");
    }

    [[nodiscard]] std::unique_ptr<Visual2DNode> MakeContent(Visual2DCanvas& canvas, const Rect bounds)
    {
        auto content = std::make_unique<Visual2DNode>(canvas.Root().NodeIds(), "Content");
        content->SetBounds(bounds);
        return content;
    }

    [[nodiscard]] std::size_t CountType(const std::vector<Action>& actions, const ActionType type)
    {
        std::size_t count = 0;
        for (const Action& action : actions)
            count += action.Type() == type ? 1 : 0;
        return count;
    }

    void TestOverlayLayer()
    {
        Visual2DCanvas canvas;
        Visual2DNode& below = CreateButton(canvas.Root(), {-100, -50, 200, 100}, L"Below");
        Visual2DNode& owner = canvas.Root().CreateChild("Owner");
        Visual2DOverlayLayer& layer = canvas.Overlays();
        OverlayPolicy popup;
        popup.outsidePress = OutsidePress::Dismisses;
        popup.exclusiveInTier = true;
        const OverlayId first = layer.Open(owner.Id(), MakeContent(canvas, {300, 200, 100, 50}), popup);
        Check(layer.IsOpen(first) && layer.OpenCount() == 1 && layer.Content(first) != nullptr, "Opened content is open");
        const auto packets = canvas.BuildDrawList();
        Check(!packets.empty(), "The tree still draws below the layer");

        Visual2DInputRouter router;
        Pointer(router, canvas, CenterOf(below), true, true, false);
        Pointer(router, canvas, CenterOf(below), false, false, true);
        const auto actions = canvas.TakeActions();
        Check(CountType(actions, ActionType::Clicked) == 0 && CountType(actions, ActionType::Dismissed) == 1,
              "A press outside dismissed content and never reached the button below");
        Check(!layer.IsOpen(first) && !actions.empty() && actions.front().source == owner.Id(),
              "Dismissed comes from the owner");

        const OverlayId second = layer.Open(owner.Id(), MakeContent(canvas, {0, 0, 10, 10}), popup);
        const OverlayId third = layer.Open(owner.Id(), MakeContent(canvas, {0, 0, 10, 10}), popup);
        Check(!layer.IsOpen(second) && layer.IsOpen(third) && CountType(canvas.TakeActions(), ActionType::Dismissed) == 1,
              "Exclusive content closes the open content of its tier");

        OverlayPolicy hint;
        hint.tier = OverlayTier::Hint;
        const OverlayId tip = layer.Open(owner.Id(), MakeContent(canvas, {-100, -50, 200, 100}), hint);
        Check(layer.Close(third) && !layer.Close(third), "Close works once");
        Pointer(router, canvas, CenterOf(below), true, true, false);
        Pointer(router, canvas, CenterOf(below), false, false, true);
        Check(CountType(canvas.TakeActions(), ActionType::Clicked) == 1, "A hint lets presses through");

        Check(canvas.RemoveNode(owner.Id()), "The owner can be removed");
        canvas.Update(0.0);
        Check(!layer.IsOpen(tip) && layer.OpenCount() == 0, "Content whose owner left the tree closes by itself");
        {
            Visual2DNode& left = canvas.Root().CreateChild("LeftOwner");
            Visual2DNode& right = canvas.Root().CreateChild("RightOwner");
            const OverlayId a = layer.Open(left.Id(), MakeContent(canvas, {0, 0, 10, 10}), hint);
            const OverlayId b = layer.Open(right.Id(), MakeContent(canvas, {0, 0, 10, 10}), hint);
            const OverlayId c = layer.Open(right.Id(), MakeContent(canvas, {0, 0, 10, 10}), hint);
            static_cast<void>(canvas.RemoveNode(left.Id()));
            static_cast<void>(canvas.RemoveNode(right.Id()));
            canvas.Update(0.0);
            Check(!layer.IsOpen(a) && !layer.IsOpen(b) && !layer.IsOpen(c) && layer.OpenCount() == 0,
                  "Every content whose owner left closes in the same Update");
        }
        Visual2DNode* layerNode = Child(canvas.Root(), "Visual2D.OverlayLayer");
        Check(!layer.KeyboardScope().has_value() && layerNode && !canvas.RemoveNode(layerNode->Id()),
              "Nothing confines the keyboard now; the layer itself cannot be removed");

        // Keyboard: confining content keeps the focus inside it.
        Visual2DNode& keeper = canvas.Root().CreateChild("Keeper");
        Visual2DNode& outside = CreateTextField(canvas.Root(), {-300, 200, 100, 30}, {}, {}, "Outside");
        auto dialog = MakeContent(canvas, {-50, -50, 100, 100});
        Visual2DNode& inside = CreateTextField(*dialog, {0, 0, 100, 30}, {}, {}, "Inside");
        OverlayPolicy modal;
        modal.tier = OverlayTier::Modal;
        modal.outsidePress = OutsidePress::Blocked;
        modal.confinesKeyboard = true;
        Visual2DKeyboardRouter keyboard;
        Check(keyboard.Focus(canvas, outside.Id(), nullptr), "Before the dialog the tree field takes the focus");
        const OverlayId dialogId = layer.Open(keeper.Id(), std::move(dialog), modal);
        Check(layer.KeyboardScope().has_value(), "Confining content names the keyboard scope");
        static_cast<void>(keyboard.Process({}, {}));
        Check(!keyboard.HasFocus() && !keyboard.Focus(canvas, outside.Id(), nullptr),
              "Confining content takes the focus from outside and refuses it there");
        Check(keyboard.Focus(canvas, inside.Id(), nullptr), "A field inside the confining content takes the focus");
        const KeyboardCanvas entry{&canvas, &router, {}};
        static_cast<void>(keyboard.Process({&entry, 1}, {}));
        Check(keyboard.HasFocus(), "The focus inside stays");
        keyboard.Reset();
        canvas.SetViewportSize({1920, 1080});
        Visual2DNode* scrim = layer.Content(dialogId) ? layer.Content(dialogId)->Parent() : nullptr;
        Visual2DNode* scrimNode = scrim ? Child(*scrim, "Overlay.Scrim") : nullptr;
        Check(scrimNode && Near(scrimNode->NodeSize().width, canvas.LogicalSize().width),
              "A resized Canvas resizes the scrim");
        Check(layer.Close(dialogId) && !layer.KeyboardScope().has_value(), "Closing the dialog frees the keyboard");
    }

    // Short stress: opening and closing many overlays and many wheel turns leave nothing behind and stay quick.
    void TestStress()
    {
        using Clock = std::chrono::steady_clock;
        Visual2DCanvas canvas;
        Visual2DNode& owner = canvas.Root().CreateChild("Owner");
        OverlayPolicy popup;
        popup.outsidePress = OutsidePress::Dismisses;
        const auto start = Clock::now();
        for (int round = 0; round < 10000; ++round)
        {
            const OverlayId id = canvas.Overlays().Open(owner.Id(), MakeContent(canvas, {0, 0, 50, 50}), popup);
            static_cast<void>(canvas.Overlays().Close(id));
        }
        canvas.Update(0.0);
        const double overlayMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        Visual2DNode* layer = Child(canvas.Root(), "Visual2D.OverlayLayer");
        Check(canvas.Overlays().OpenCount() == 0 && layer != nullptr && layer->Children().empty(),
              "10,000 opened and closed overlays leave no node");

        Visual2DNode& node = CreateScrollView(canvas.Root(), {0, 0, 200, 100});
        auto& view = *node.GetComponent<ScrollViewComponent>();
        view.SetContentLength(100000);
        static_cast<void>(CreateScrollbar(node, {188, 0, 12, 100}));
        Visual2DInputRouter router;
        const auto wheelStart = Clock::now();
        for (int turn = 0; turn < 10000; ++turn)
            Pointer(router, canvas, CenterOf(node), false, false, false, turn % 2 == 0 ? -1.0F : -2.0F);
        const double wheelMs = std::chrono::duration<double, std::milli>(Clock::now() - wheelStart).count();
        Check(view.Offset() > 0.0F, "10,000 wheel turns scroll the view");
        std::cout << "Controls stress: 10,000 overlay open/close " << overlayMs << " ms, 10,000 wheel turns " << wheelMs
                  << " ms" << std::endl;
    }
}

int TestVisual2DControls()
{
    failures = 0;
    TestStylesAndFonts();
    TestScrollView();
    TestWheelBubbling();
    TestDragScroll();
    TestScrollbar();
    TestScrollbarEdges();
    TestOverlayLayer();
    TestStress();
    if (failures == 0)
        std::cout << "Visual2D controls: styles, scroll view, wheel bubbling, scrollbar and overlay layer passed." << std::endl;
    return failures;
}

#include "Visual2DUpdateTests.h"
#include "PhantomCore.h"

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    struct Probe
    {
        int updates{};
        int returned{};
        int destroyed{};
        bool ownerAvailable{true};
    };

    void Require(bool condition, std::string_view message)
    {
        if (!condition) throw std::runtime_error(std::string(message));
    }

    template<int Tag> class UpdateAction final : public Visual2DComponent
    {
    public:
        explicit UpdateAction(Probe& probe, std::function<void(Visual2DNode&)> action = {})
            : probe_(probe), action_(std::move(action)) {}
        ~UpdateAction() override
        {
            ++probe_.destroyed;
            probe_.ownerAvailable = probe_.ownerAvailable && !Owner().Name().empty();
        }
        void Update(double) override
        {
            ++probe_.updates;
            if (action_) action_(Owner());
            ++probe_.returned;
        }
    private:
        Probe& probe_;
        std::function<void(Visual2DNode&)> action_;
    };

    void TestComponentChanges()
    {
        Probe first, removed, survivor, replacement, child, lateAdded;
        Visual2DCanvas canvas;
        auto& host = canvas.Root().CreateChild("host");
        host.AddComponent<UpdateAction<1>>(first, [&](Visual2DNode& owner)
        {
            Require(owner.RemoveComponent<UpdateAction<2>>(), "remove later component");
            Require(owner.RemoveComponent<UpdateAction<1>>(), "remove current component");
            Require(owner.GetComponent<UpdateAction<1>>() == nullptr &&
                owner.GetComponent<UpdateAction<2>>() == nullptr, "removed components disappear immediately");
            Require(first.destroyed == 0 && removed.destroyed == 0, "component destruction waits for Update");
            owner.AddComponent<UpdateAction<1>>(replacement);
            [&]<std::size_t... Index>(std::index_sequence<Index...>)
            {
                (owner.AddComponent<UpdateAction<static_cast<int>(Index) + 10>>(lateAdded), ...);
            }(std::make_index_sequence<16>{});
            owner.CreateChild("created before child phase").AddComponent<UpdateAction<3>>(child);
        });
        host.AddComponent<UpdateAction<2>>(removed);
        host.AddComponent<UpdateAction<4>>(survivor);
        canvas.Update(0.01);
        Require(first.updates == 1 && first.returned == 1 && first.destroyed == 1 &&
            removed.updates == 0 && removed.destroyed == 1 && survivor.updates == 1,
            "component self/sibling deletion preserves remaining visits");
        Require(replacement.updates == 0 && lateAdded.updates == 0 && child.updates == 1,
            "same component phase additions wait; later child phase additions run now");
        Require(first.ownerAvailable && removed.ownerAvailable, "removed components retain a live Owner");
        canvas.Update(0.01);
        Require(replacement.updates == 1 && lateAdded.updates == 16 && survivor.updates == 2 && child.updates == 2,
            "deferred component addition runs exactly once next Update");
    }

    void TestChildChanges()
    {
        Probe first, skippedComponent, skippedDescendant, sibling, survivor, added;
        Visual2DCanvas canvas;
        auto& host = canvas.Root().CreateChild("host");
        auto& current = host.CreateChild("current");
        auto& later = host.CreateChild("removed sibling");
        const auto laterId = later.Id();
        const auto currentId = current.Id();
        current.AddComponent<UpdateAction<1>>(first, [&](Visual2DNode&)
        {
            Require(canvas.RemoveNode(laterId) && canvas.RemoveNode(currentId), "remove sibling and self node");
            Require(canvas.FindNode(laterId) == nullptr && canvas.FindNode(currentId) == nullptr,
                "removed nodes disappear immediately");
            Require(first.destroyed == 0 && sibling.destroyed == 0, "node destruction waits for Update");
            for (int index = 0; index < 128; ++index)
                host.CreateChild("added sibling").AddComponent<UpdateAction<1>>(added);
        });
        current.AddComponent<UpdateAction<2>>(skippedComponent);
        current.CreateChild("removed descendant").AddComponent<UpdateAction<1>>(skippedDescendant);
        later.AddComponent<UpdateAction<1>>(sibling);
        host.CreateChild("surviving sibling").AddComponent<UpdateAction<1>>(survivor);
        canvas.Update(0.01);
        Require(first.updates == 1 && first.returned == 1 && first.destroyed == 1 &&
            sibling.updates == 0 && sibling.destroyed == 1 && survivor.updates == 1 &&
            skippedComponent.updates == 0 && skippedComponent.destroyed == 1 &&
            skippedDescendant.updates == 0 && skippedDescendant.destroyed == 1,
            "removed subtrees stop; surviving sibling remains valid after vector growth");
        Require(added.updates == 0, "children added during their parent child phase wait");
        canvas.Update(0.01);
        Require(added.updates == 128 && survivor.updates == 2, "added siblings run next Update once each");
    }

    void TestAncestorAndFuturePhase()
    {
        Probe current, skipped, later, futureFirst, futureAdded, futureChild;
        Visual2DCanvas canvas;
        auto& outer = canvas.Root().CreateChild("removed ancestor");
        auto& leaf = outer.CreateChild("current descendant");
        const auto outerId = outer.Id();
        auto& future = canvas.Root().CreateChild("future sibling");
        future.AddComponent<UpdateAction<1>>(futureFirst);
        leaf.AddComponent<UpdateAction<1>>(current, [&](Visual2DNode& owner)
        {
            Require(owner.RemoveComponent<UpdateAction<1>>(), "retire component before its owner subtree");
            Require(canvas.RemoveNode(outerId), "remove ancestor while a descendant is updating");
            Require(current.destroyed == 0, "current callback survives ancestor removal");
            future.AddComponent<UpdateAction<2>>(futureAdded);
            future.CreateChild("future child").AddComponent<UpdateAction<1>>(futureChild);
        });
        leaf.AddComponent<UpdateAction<2>>(skipped);
        outer.CreateChild("removed later descendant").AddComponent<UpdateAction<1>>(later);
        canvas.Update(0.01);
        Require(current.updates == 1 && current.returned == 1 && current.destroyed == 1 &&
            current.ownerAvailable && skipped.updates == 0 && later.updates == 0,
            "ancestor deletion stops remaining descendants and keeps retired component Owner alive");
        Require(futureFirst.updates == 1 && futureAdded.updates == 1 && futureChild.updates == 1,
            "additions before an unvisited node's phase run this Update");
    }

    void TestExceptionCleanup()
    {
        Probe removed, survivor;
        Visual2DCanvas canvas;
        auto& node = canvas.Root().CreateChild("throwing node");
        const auto id = node.Id();
        node.AddComponent<UpdateAction<1>>(removed, [&](Visual2DNode& owner)
        {
            // A second Update of the same Canvas from a callback breaks the contract and ends the process
            // (CoreContractTests, node-recursive-update).
            Require(owner.RemoveComponent<UpdateAction<1>>() && canvas.RemoveNode(id),
                "remove active component and node before throwing");
            throw std::runtime_error("expected update exception");
        });
        canvas.Root().CreateChild("surviving node").AddComponent<UpdateAction<1>>(survivor);
        bool caught{};
        try { canvas.Update(0.01); }
        catch (const std::runtime_error& error)
        { caught = std::string_view(error.what()) == "expected update exception"; }
        Require(caught && removed.destroyed == 1 && removed.ownerAvailable && survivor.updates == 0,
            "exception unwinding destroys retired objects after callbacks leave");
        canvas.Update(0.01);
        Require(survivor.updates == 1, "exception cleanup leaves the next Update usable");
    }

    void TestRetirementQueue()
    {
        Probe removed, immediate;
        Visual2DCanvas canvas;
        constexpr int count = 2048;
        for (int index = 0; index < count; ++index)
        {
            auto& node = canvas.Root().CreateChild("retired node");
            node.AddComponent<UpdateAction<1>>(removed, [&](Visual2DNode& owner)
            { Require(canvas.RemoveNode(owner.Id()), "remove current queued node"); });
        }
        canvas.Update(0.01);
        Require(removed.updates == count && removed.returned == count && removed.destroyed == count,
            "many retired siblings finish callbacks and release without recursive queue destruction");
        auto& node = canvas.Root().CreateChild("outside Update");
        node.AddComponent<UpdateAction<1>>(immediate);
        Require(canvas.RemoveNode(node.Id()) && immediate.destroyed == 1,
            "removal outside Update still destroys immediately");
    }

    // Writes what its Owner looks like at the moment this component is destroyed.
    template<int Tag> class DestroyLog final : public Visual2DComponent
    {
    public:
        DestroyLog(std::vector<std::string>& log, std::string label) : log_(log), label_(std::move(label)) {}
        ~DestroyLog() override
        {
            log_.push_back(Owner().Name() + "/" + label_ + "/children=" + std::to_string(Owner().Children().size()));
        }
    private:
        std::vector<std::string>& log_;
        std::string label_;
    };

    // A removed subtree is destroyed components first, then children, each in the order it was added, and a
    // component sees its Owner whole, children included, while it is destroyed.
    void TestDestructionOrder()
    {
        std::vector<std::string> log;
        Visual2DCanvas canvas;
        auto& host = canvas.Root().CreateChild("host");
        host.AddComponent<DestroyLog<1>>(log, "A");
        host.AddComponent<DestroyLog<2>>(log, "B");
        auto& first = host.CreateChild("first");
        first.AddComponent<DestroyLog<3>>(log, "C");
        first.CreateChild("grandchild").AddComponent<DestroyLog<4>>(log, "D");
        host.CreateChild("second").AddComponent<DestroyLog<5>>(log, "E");
        Require(canvas.RemoveNode(host.Id()), "the subtree is removed");
        const std::vector<std::string> expected{"host/A/children=2", "host/B/children=2", "first/C/children=1",
            "grandchild/D/children=0", "second/E/children=0"};
        Require(log == expected, "a subtree is destroyed components first, then children front to back");
        // The same subtree removed while an Update runs is destroyed in the same order when the Update ends.
        log.clear();
        auto& later = canvas.Root().CreateChild("host");
        later.AddComponent<DestroyLog<1>>(log, "A");
        later.AddComponent<DestroyLog<2>>(log, "B");
        auto& firstLater = later.CreateChild("first");
        firstLater.AddComponent<DestroyLog<3>>(log, "C");
        firstLater.CreateChild("grandchild").AddComponent<DestroyLog<4>>(log, "D");
        later.CreateChild("second").AddComponent<DestroyLog<5>>(log, "E");
        const NodeId laterId = later.Id();
        Probe trigger;
        canvas.Root().CreateChild("trigger").AddComponent<UpdateAction<1>>(
            trigger, [&](Visual2DNode&) { Require(canvas.RemoveNode(laterId), "removal during Update"); });
        canvas.Update(0.01);
        Require(log == expected, "a subtree removed during an Update is destroyed in the same order when it ends");
    }

    // Records the pointer events its node receives.
    class EventProbe final : public Visual2DComponent
    {
    public:
        explicit EventProbe(std::vector<PointerEventType>& events) : events_(events) {}
        void OnPointerEnter(const PointerEvent& event, std::vector<Action>&) override { Record(event); }
        void OnPointerLeave(const PointerEvent& event, std::vector<Action>&) override { Record(event); }
        void OnPointerMove(const PointerEvent& event, std::vector<Action>&) override { Record(event); }
        void OnPointerWheel(const PointerEvent& event, std::vector<Action>&) override { Record(event); }
        void OnPointerPress(const PointerEvent& event, std::vector<Action>&) override { Record(event); }
        void OnPointerRelease(const PointerEvent& event, std::vector<Action>&) override { Record(event); }
        void OnPointerClick(const PointerEvent& event, std::vector<Action>&) override { Record(event); }
    private:
        void Record(const PointerEvent& event) { events_.push_back(event.Type()); }
        std::vector<PointerEventType>& events_;
    };

    PointerInput PointerAt(const Point position)
    {
        PointerInput input{};
        input.position = position;
        return input;
    }

    // A Click handler removes the panel that holds its own button. Process keeps the removed nodes alive until
    // it returns, so the remaining steps and components never touch freed memory.
    void TestClickRemovesOwnPanel()
    {
        Probe button, sibling;
        Visual2DCanvas canvas;
        auto& panel = canvas.Root().CreateChild("panel");
        panel.SetBounds({0.0F, 0.0F, 200.0F, 200.0F});
        const auto panelId = panel.Id();
        auto& node = panel.CreateChild("button");
        node.SetBounds({10.0F, 10.0F, 100.0F, 40.0F});
        node.AddComponent<RectangleCollider2DComponent>();
        node.AddComponent<ButtonBehaviorComponent>();
        node.AddComponent<UpdateAction<1>>(button);
        std::vector<PointerEventType> events;
        node.AddComponent<PointerReceiverComponent>(
            [&](Visual2DNode& owner, const PointerEvent& event, std::vector<Action>&)
            {
                events.push_back(event.Type());
                if (event.Type() == PointerEventType::Press)
                {
                    canvas.Update(0.0);
                    canvas.Update(0.0);
                }
                if (event.Type() != PointerEventType::Click)
                    return;
                Require(canvas.RemoveNode(panelId), "a Click handler removes its own panel");
                Require(canvas.FindNode(panelId) == nullptr && canvas.FindNode(owner.Id()) == nullptr,
                    "the removed panel leaves the tree at once");
                Require(button.destroyed == 0 && owner.Name() == "button",
                    "the handler's node stays alive until Process returns");
            });
        // Removing the panel ends the dispatch on the node, so this later component sees no Click.
        node.AddComponent<UpdateAction<2>>(sibling);
        node.AddComponent<EventProbe>(events);

        Visual2DInputRouter router;
        PointerInput input = PointerAt({50.0F, 30.0F});
        router.Process(canvas, input);
        input.leftButtonDown = true;
        input.leftButtonPressed = true;
        router.Process(canvas, input);
        Require(button.updates == 2, "an Update from a pointer handler runs and may run again");
        input.leftButtonDown = false;
        input.leftButtonPressed = false;
        input.leftButtonReleased = true;
        router.Process(canvas, input);

        const std::vector expected{PointerEventType::Enter, PointerEventType::Enter, PointerEventType::Move,
            PointerEventType::Move, PointerEventType::Press, PointerEventType::Press, PointerEventType::Release,
            PointerEventType::Release, PointerEventType::Click};
        Require(events == expected, "events keep their order until the handler removes the panel");
        Require(button.destroyed == 1 && button.ownerAvailable && sibling.destroyed == 1 && sibling.ownerAvailable,
            "Process destroys the removed panel after the handlers return");
        const auto actions = canvas.TakeActions();
        Require(actions.size() == 1 && actions[0].Type() == ActionType::Clicked,
            "the button's own Click before the handler still reports its action");

        input.leftButtonReleased = false;
        input.position = {300.0F, 300.0F};
        router.Process(canvas, input);
        Require(!router.HoveredNode().has_value() && !router.CapturedNode().has_value(), "the router lets go of the removed button");

        Probe outside;
        auto& later = canvas.Root().CreateChild("outside Process");
        later.AddComponent<UpdateAction<1>>(outside);
        Require(canvas.RemoveNode(later.Id()) && outside.destroyed == 1,
            "removal outside Update and Process still destroys immediately");
    }

    // A collider node that records its pointer events.
    Visual2DNode& AddProbeNode(Visual2DCanvas& canvas, const Rect bounds, std::vector<PointerEventType>& events)
    {
        auto& node = canvas.Root().CreateChild("probe");
        node.SetBounds(bounds);
        node.AddComponent<RectangleCollider2DComponent>();
        node.AddComponent<EventProbe>(events);
        return node;
    }

    // One Process holds a release and a press when an Update takes longer than the gap between them. The press held
    // since an earlier Process ends first, and the press of this Process keeps its capture while the button is down.
    void TestReleaseAndPressInOneProcess()
    {
        using enum PointerEventType;
        Visual2DCanvas canvas;
        std::vector<PointerEventType> first, second;
        auto& a = AddProbeNode(canvas, {0.0F, 0.0F, 100.0F, 40.0F}, first);
        auto& b = AddProbeNode(canvas, {0.0F, 60.0F, 100.0F, 40.0F}, second);
        const Point onA{50.0F, 20.0F}, onB{50.0F, 80.0F};
        Visual2DInputRouter router;
        const auto process = [&](const Point at, const bool down, const bool pressed, const bool released)
        {
            PointerInput input = PointerAt(at);
            input.leftButtonDown = down;
            input.leftButtonPressed = pressed;
            input.leftButtonReleased = released;
            router.Process(canvas, input);
        };

        // Held on A, then released and pressed again on B inside one Process.
        process(onA, true, true, false);
        first.clear();
        process(onB, true, true, true);
        Require(first == std::vector{Leave, Move, Release} && !a.IsPressed(),
            "the press held on the first node ends: last Move, Release, no Click away from it");
        Require(second == std::vector{Enter, Press, Move} && b.IsPressed() && router.CapturedNode() == b.Id(),
            "the new press captures the second node and waits for its own release");
        second.clear();
        process(onB, false, false, true);
        Require(second == std::vector{Release, Click} && !b.IsPressed() && !router.CapturedNode().has_value(),
            "the later release clicks the second node");

        // The same on one node: both clicks arrive.
        first.clear();
        process(onA, true, true, false);
        process(onA, true, true, true);
        Require(a.IsPressed() && router.CapturedNode() == a.Id(), "a node pressed again stays pressed while held");
        process(onA, false, false, true);
        Require(first == std::vector{Enter, Press, Move, Release, Click, Press, Release, Click} && !a.IsPressed(),
            "two presses on one node are two clicks");

        // Held, then released, pressed and released again: the second click completes in the same Process.
        first.clear();
        process(onA, true, true, false);
        process(onA, false, true, true);
        Require(first == std::vector{Press, Release, Click, Press, Release, Click} && !a.IsPressed() &&
                    !router.CapturedNode().has_value(),
            "a press that also ended inside the Process clicks at once");

        // No press held before: a whole click inside one Process, and a press still held at its end.
        first.clear();
        process(onA, false, true, true);
        Require(first == std::vector{Press, Release, Click} && !router.CapturedNode().has_value(),
            "a press and its release in one Process are one click");
        first.clear();
        process(onA, true, true, true);
        Require(first == std::vector{Press} && a.IsPressed() && router.CapturedNode() == a.Id(),
            "a press still held at the end of the Process keeps its capture");
        process(onA, false, false, true);
        Require(first == std::vector{Press, Release, Click} && !a.IsPressed(), "and clicks when it is released");
    }

    // A node that was hidden or disabled while hovered is entered again when it is back under the pointer.
    void TestHoverAfterHiddenOrDisabled()
    {
        using enum PointerEventType;
        Visual2DCanvas canvas;
        std::vector<PointerEventType> events;
        auto& node = AddProbeNode(canvas, {0.0F, 0.0F, 100.0F, 40.0F}, events);
        Visual2DInputRouter router;
        router.Process(canvas, PointerAt({50.0F, 20.0F}));
        Require(node.IsHovered() && events == std::vector{Enter, Move}, "the node under the pointer is hovered");

        events.clear();
        node.SetEnabled(false);
        node.SetEnabled(true);
        Require(!node.IsHovered(), "disabling a node ends its hover");
        router.Process(canvas, PointerAt({51.0F, 20.0F}));
        Require(node.IsHovered() && events == std::vector{Leave, Enter, Move},
            "a node enabled again under the moving pointer is entered again");

        events.clear();
        node.SetVisible(false);
        node.SetVisible(true);
        router.InvalidateHitTest();
        router.Process(canvas, PointerAt({51.0F, 20.0F}));
        Require(node.IsHovered() && events == std::vector{Leave, Enter, Move},
            "a node shown again under the resting pointer is entered again after InvalidateHitTest");
        events.clear();
        router.Process(canvas, PointerAt({52.0F, 20.0F}));
        Require(node.IsHovered() && events == std::vector{Move}, "a node that kept its hover is not entered twice");
    }
}

int TestVisual2DUpdates()
{
    try
    {
        TestComponentChanges();
        TestChildChanges();
        TestAncestorAndFuturePhase();
        TestExceptionCleanup();
        TestRetirementQueue();
        TestClickRemovesOwnPanel();
        TestReleaseAndPressInOneProcess();
        TestHoverAfterHiddenOrDisabled();
        TestDestructionOrder();
        std::cout << "Visual2D Update mutation and lifetime tests passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Visual2D Update regression: " << error.what() << '\n';
        return 1;
    }
}

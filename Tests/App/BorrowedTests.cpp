#include "BorrowedTests.h"
#include "ChildProcess.h"
#include "PhantomCore.h"

#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    int failureCount = 0;
    constexpr bool ChecksBorrows = PHANTOMCORE_CHECK_BORROWS != 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    // A named object that lends itself; the anchor is its last member, as the header asks.
    class Lender
    {
    public:
        explicit Lender(std::string name) : name_(std::move(name))
        {
        }
        [[nodiscard]] const std::string& Name() const noexcept
        {
            return name_;
        }
        [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
        {
            return borrows_;
        }

    private:
        std::string name_;
        [[msvc::no_unique_address]] BorrowAnchor borrows_;
    };

    class DerivedLender final : public Lender
    {
    public:
        DerivedLender() : Lender("derived")
        {
        }
    };

    struct Counter
    {
        int value{};
        [[msvc::no_unique_address]] BorrowAnchor borrows;
        [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
        {
            return borrows;
        }
    };

    // Without checks a Borrowed is a T* and an anchor takes no space.
    static_assert(ChecksBorrows || sizeof(Borrowed<Lender>) == sizeof(Lender*));
    static_assert(ChecksBorrows || std::is_trivially_copyable_v<Borrowed<Lender>>);
    static_assert(ChecksBorrows || sizeof(Counter) == sizeof(int));
    static_assert(std::is_nothrow_copy_constructible_v<Borrowed<Lender>>);
    static_assert(std::is_convertible_v<Borrowed<DerivedLender>, Borrowed<Lender>>);
    static_assert(std::is_convertible_v<Borrowed<Lender>, Borrowed<const Lender>>);
    static_assert(!std::is_convertible_v<Borrowed<const Lender>, Borrowed<Lender>>);

    // Engine types that lend themselves; the values take no more space without checks.
    static_assert(Lendable<NodeIdSource> && Lendable<BackgroundRelease> && Lendable<TextRenderStatistics>);
    static_assert(Lendable<IGameClient> && Lendable<IEngineDiagnosticSink>);
    static_assert(ChecksBorrows || sizeof(NodeIdSource) == sizeof(NodeId) + sizeof(std::uint64_t));
    static_assert(ChecksBorrows || sizeof(TextRenderStatistics) == 9 * sizeof(std::size_t));
    static_assert(ChecksBorrows || sizeof(EngineServices) == 9 * sizeof(void*));
    static_assert(std::is_aggregate_v<EngineServices> && std::is_aggregate_v<TextRenderStatistics>);

    // Count is the live borrows in checked builds and always 0 without checks.
    void CheckCount(const Lender& lender, const std::size_t borrows, const std::string_view description)
    {
        Check(lender.Borrows().Count() == (ChecksBorrows ? borrows : 0), description);
    }

    void TestCounts()
    {
        Lender lender("counts");
        const Borrowed<Lender> empty;
        Check(!empty && empty.Get() == nullptr, "A default Borrowed is empty.");
        {
            Borrowed<Lender> first(lender);
            CheckCount(lender, 1, "Borrowing counts once.");
            Check(first && first.Get() == &lender && &*first == &lender, "A Borrowed points at its object.");
            Check(first->Name() == "counts" && first == &lender, "-> reaches the object and == compares it.");
            Borrowed<Lender> copy = first;
            CheckCount(lender, 2, "A copy borrows too.");
            {
                Borrowed<Lender> source = copy;
                const Borrowed<Lender> moved = std::move(source);
                CheckCount(lender, 4, "Moving is copying: the source still borrows until it ends.");
                Check(moved == copy, "The moved-to Borrowed points at the object.");
            }
            CheckCount(lender, 2, "The moved pair ends both borrows.");
            copy.Reset();
            CheckCount(lender, 1, "Reset ends one borrow.");
            Check(!copy, "A reset Borrowed is empty.");
            Borrowed<Lender>& self = first;
            first = self;
            CheckCount(lender, 1, "Self-assignment keeps the count.");
            copy = first;
            CheckCount(lender, 2, "Assigning to an empty Borrowed borrows.");
            Lender other("other");
            copy = Borrowed<Lender>(other);
            CheckCount(lender, 1, "Reassigning moves the borrow to the other object.");
            CheckCount(other, 1, "The other object counts the new borrow.");
            copy.Reset();
            CheckCount(other, 0, "Its count returns to 0.");
            const Borrowed<const Lender> constant = first;
            CheckCount(lender, 2, "A const borrow of a T counts on the same anchor.");
        }
        CheckCount(lender, 0, "Leaving the scope ends every borrow.");
        DerivedLender derived;
        {
            const Borrowed<DerivedLender> exact(derived);
            const Borrowed<Lender> asBase = exact;
            CheckCount(derived, 2, "A borrow as the base counts on the same anchor.");
            Check(asBase.Get() == &derived, "The base borrow points at the derived object.");
        }
        CheckCount(derived, 0, "Base borrows end too.");
        Lender copied(lender);
        {
            const Borrowed<Lender> borrow(lender);
            Lender fresh(lender);
            CheckCount(fresh, 0, "A copy of a borrowed object starts with no borrows.");
            fresh = lender;
            CheckCount(fresh, 0, "Assigning a borrowed object does not take its borrows.");
            CheckCount(lender, 1, "The original keeps its borrow.");
        }
        CheckCount(copied, 0, "A copied object is not borrowed.");
        {
            Lender source("source");
            const Borrowed<Lender> borrow(source);
            const Lender moved(std::move(source));
            CheckCount(moved, 0, "A moved-to object starts with no borrows.");
            Lender assigned("assigned");
            const Borrowed<Lender> kept(assigned);
            assigned = Lender("temporary");
            CheckCount(assigned, 1, "Move-assigning an object keeps its own borrows.");
            Check(kept.Get() == &assigned, "Its borrow still points at it.");
        }
    }

    // A vector that grows moves its Borrowed to new storage; each borrow is relinked and none is lost or doubled.
    void TestRelocation()
    {
        Lender lender("relocated");
        constexpr std::size_t Borrows = 1'000;
        {
            std::vector<Borrowed<Lender>> borrows;
            for (std::size_t index = 0; index < Borrows; ++index)
                borrows.emplace_back(lender);
            CheckCount(lender, Borrows, "Growing a vector of borrows keeps one borrow per element.");
            borrows.erase(borrows.begin(), borrows.begin() + Borrows / 2);
            CheckCount(lender, Borrows / 2, "Erasing elements ends their borrows.");
        }
        CheckCount(lender, 0, "Dropping the vector ends every borrow.");
    }

    void TestThreads()
    {
        Lender shared("threads");
        constexpr int Rounds = 100'000;
        const auto borrowMany = [&shared]
        {
            for (int round = 0; round < Rounds; ++round)
            {
                Borrowed<Lender> borrow(shared);
                [[maybe_unused]] const Borrowed<const Lender> copy = borrow;
                borrow.Reset();
            }
        };
        {
            std::jthread first(borrowMany);
            std::jthread second(borrowMany);
        }
        CheckCount(shared, 0, "Two threads borrowing one object leave no borrow behind.");
    }

    // Many objects, each borrowed and let go; the count of each returns to 0. Prints the time for a checked build.
    void TestManyTargets()
    {
        constexpr std::size_t Targets = 10'000;
        constexpr int Rounds = 10;
        std::vector<Counter> counters(Targets);
        std::vector<Borrowed<Counter>> borrows;
        borrows.reserve(Targets);
        const auto start = std::chrono::steady_clock::now();
        for (int round = 0; round < Rounds; ++round)
        {
            for (auto& counter : counters)
                borrows.emplace_back(counter);
            for (auto& borrow : borrows)
                ++borrow->value;
            borrows.clear();
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        bool counted = true;
        for (const auto& counter : counters)
            counted = counted && counter.value == Rounds && counter.borrows.Count() == 0;
        Check(counted, "Every object was reached each round and ends with no borrow.");
        std::cout << "Borrowed: " << Targets * Rounds << " borrows in "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms.\n";
    }

    // Runs an action on its node in each Update (a removal made there is deferred to the end of the Update).
    class OnUpdate final : public Visual2DComponent
    {
    public:
        explicit OnUpdate(std::function<void(Visual2DNode&)> action) : action_(std::move(action))
        {
        }
        void Update(double) override
        {
            if (action_)
                action_(Owner());
        }

    private:
        std::function<void(Visual2DNode&)> action_;
    };

    // Nodes and Canvases lend themselves; a borrow ended first lets them go.
    void TestEngineTargets()
    {
        Visual2DCanvas canvas;
        Visual2DNode& row = canvas.Root().CreateChild("row");
        {
            const Borrowed<Visual2DNode> borrow(row);
            const Borrowed<const Visual2DCanvas> canvasBorrow(canvas);
            Check(row.Borrows().Count() == (ChecksBorrows ? 1U : 0U), "A node counts its borrow.");
            Check(canvas.Borrows().Count() == (ChecksBorrows ? 1U : 0U), "A Canvas counts its borrow.");
            Check(borrow->Name() == "row", "The borrow reaches the node.");
        }
        Check(canvas.RemoveNode(row.Id()), "A node whose borrows ended is removed.");

        const Borrowed<Visual2DNode> none(static_cast<Visual2DNode*>(nullptr));
        Check(!none, "A null pointer makes an empty borrow.");
        Visual2DNode& kept = canvas.Root().CreateChild("kept");
        const Borrowed<Visual2DNode> fromPointer(&kept);
        Check(fromPointer.Get() == &kept, "A pointer that is not null is borrowed.");
        Check(kept.Borrows().Count() == (ChecksBorrows ? 1U : 0U), "It counts like a reference borrow.");

        // A node that removes itself in its Update ends the borrow there first; it goes at the end of the Update.
        Visual2DNode& updating = canvas.Root().CreateChild("updating");
        auto held = std::make_shared<Borrowed<Visual2DNode>>(updating);
        updating.AddComponent<OnUpdate>([&canvas, held](Visual2DNode& owner) {
            held->Reset();
            static_cast<void>(canvas.RemoveNode(owner.Id()));
        });
        canvas.Update(0.01);
        Check(canvas.FindNode(updating.Id()) == nullptr, "The node removed in its Update is gone after it.");
    }

    // Every node borrows the source of its id from its making to its end, however it ends.
    void TestNodeIdSource()
    {
        NodeIdSource ids;
        const auto lent = [&ids] { return ids.Borrows().Count(); };
        const auto expected = [](const std::size_t nodes) { return ChecksBorrows ? nodes : 0U; };
        {
            Visual2DCanvas canvas(ids, {100.0F, 100.0F}, CanvasScaleMode::Fixed);
            const std::size_t own = lent();
            Visual2DNode& parent = canvas.Root().CreateChild("parent");
            Check(lent() == own + expected(1), "A node borrows the source of its id.");
            static_cast<void>(parent.CreateChild("leaf"));
            Check(lent() == own + expected(2), "Its child borrows it too.");
            Check(canvas.RemoveNode(parent.Id()) && lent() == own, "Removing a subtree ends the borrows of its nodes.");
            Visual2DNode& updating = canvas.Root().CreateChild("updating");
            bool heldInside = false;
            updating.AddComponent<OnUpdate>([&](Visual2DNode& owner) {
                static_cast<void>(canvas.RemoveNode(owner.Id()));
                heldInside = lent() == own + expected(1);
            });
            canvas.Update(0.01);
            Check(heldInside && lent() == own, "A removal that waits for the end of the Update borrows until then.");
            constexpr int Rounds = 1'000;
            for (int round = 0; round < Rounds; ++round)
                static_cast<void>(canvas.RemoveNode(canvas.Root().CreateChild("again").Id()));
            Check(lent() == own, "Making and removing a node again and again leaves no borrow behind.");
        }
        Check(lent() == 0, "The last node ends the last borrow, before the source goes.");
    }

    // Many nodes borrowed and let go, timed; the Canvas then destroys them, each checked with no borrow left.
    double TimeNodeBorrows(const std::size_t count)
    {
        Visual2DCanvas canvas;
        std::vector<Visual2DNode*> nodes;
        std::vector<Borrowed<Visual2DNode>> borrows;
        nodes.reserve(count);
        borrows.reserve(count);
        for (std::size_t index = 0; index < count; ++index)
            nodes.push_back(&canvas.Root().CreateChild("node"));
        const auto start = std::chrono::steady_clock::now();
        for (Visual2DNode* node : nodes)
            borrows.emplace_back(*node);
        bool counted = true;
        for (const Visual2DNode* node : nodes)
            counted = counted && node->Borrows().Count() == (ChecksBorrows ? 1U : 0U);
        borrows.clear();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        Check(counted, "Each of many nodes counts its one borrow.");
        // The Canvas destroys every node here; none is borrowed any more, so none stops the run.
        return std::chrono::duration<double, std::milli>(elapsed).count();
    }

    void TestManyNodes()
    {
        constexpr std::size_t Nodes = 10'000;
        const double single = TimeNodeBorrows(Nodes);
        const double twice = TimeNodeBorrows(Nodes * 2);
        std::cout << "Borrowed: " << Nodes << " nodes in " << single << " ms, " << Nodes * 2 << " in " << twice
                  << " ms.\n";
        // Generous: the work per borrow is constant, so the time grows about linearly with the count.
        Check(twice < single * 3.0 + 20.0, "Borrowing nodes takes time linear in their count.");
    }

    struct Violation
    {
        std::string_view kind;
        // Lines the report must hold in a checked build.
        std::string_view expected;
        std::string_view secondExpected;
        // Without checks: whether the child may run it (an empty dereference would crash instead of report).
        bool runsWithoutChecks;
    };

    void TestViolations()
    {
        constexpr Violation Violations[] = {
            {"heap-target", "\"victim\" was destroyed while borrowed 1 time(s)", "BorrowedTests.cpp(", true},
            {"value-target", "\"stack\" was destroyed while borrowed 1 time(s)", "BorrowedTests.cpp(", true},
            {"copy-outlives", "\"copied\" was destroyed while borrowed 1 time(s)", "RunBorrowViolation", true},
            {"two-borrows", "\"twice\" was destroyed while borrowed 2 time(s)", "borrowed at", true},
            {"empty", "an empty Borrowed<", "Lender", false},
            {"reset-first", "", "", true},
            {"node-removed", "\"row\" was destroyed while borrowed 1 time(s)", "BorrowedTests.cpp(", true},
            {"parent-removed", "\"leaf\" was destroyed while borrowed 1 time(s)", "BorrowedTests.cpp(", true},
            {"node-deferred", "\"deferred\" was destroyed while borrowed 1 time(s)", "BorrowedTests.cpp(", true},
            {"id-source-destroyed", "NodeIdSource was destroyed while borrowed 2 time(s)", "Visual2DNode.cpp(", true},
            {"canvas-destroyed", "Visual2DCanvas was destroyed while borrowed 1 time(s)", "BorrowedTests.cpp(",
             true},
        };
        for (const auto& violation : Violations)
        {
            const bool stops = ChecksBorrows && !violation.expected.empty();
            if (!stops && !violation.runsWithoutChecks)
                continue;
            const std::string kind(violation.kind);
            const auto child = RunThisExecutable("--borrow-violation", violation.kind);
            if (!child)
            {
                Check(false, kind + ": the child did not run or did not end in time.");
                continue;
            }
            Check(stops == (child->exitCode != 0), kind + ": exit code " + std::to_string(child->exitCode) + ".");
            if (!stops)
                continue;
            const bool named = child->output.find(violation.expected) != std::string::npos;
            Check(named && child->output.find(violation.secondExpected) != std::string::npos,
                  kind + ": the report names the object and the borrow: " + child->output);
        }
    }
} // namespace

int RunBorrowViolation(const std::string_view kind)
{
    if (kind == "heap-target")
    {
        auto target = std::make_unique<Lender>("victim");
        [[maybe_unused]] const Borrowed<Lender> borrow(*target);
        target.reset();
        return 0;
    }
    if (kind == "value-target")
    {
        Borrowed<Lender> borrow;
        {
            Lender target("stack");
            borrow = Borrowed<Lender>(target);
        }
        return 0;
    }
    if (kind == "copy-outlives")
    {
        auto target = std::make_unique<Lender>("copied");
        Borrowed<Lender> original(*target);
        [[maybe_unused]] const Borrowed<Lender> copy = original;
        original.Reset();
        target.reset();
        return 0;
    }
    if (kind == "two-borrows")
    {
        auto target = std::make_unique<Lender>("twice");
        [[maybe_unused]] const Borrowed<Lender> first(*target);
        [[maybe_unused]] const Borrowed<const Lender> second(*target);
        target.reset();
        return 0;
    }
    if (kind == "empty")
    {
        const Borrowed<Lender> empty;
        std::cout << empty->Name() << '\n';
        return 0;
    }
    if (kind == "reset-first")
    {
        auto target = std::make_unique<Lender>("released");
        Borrowed<Lender> borrow(*target);
        borrow.Reset();
        target.reset();
        return 0;
    }
    if (kind == "node-removed")
    {
        Visual2DCanvas canvas;
        Visual2DNode& row = canvas.Root().CreateChild("row");
        [[maybe_unused]] const Borrowed<Visual2DNode> borrow(row);
        static_cast<void>(canvas.RemoveNode(row.Id()));
        return 0;
    }
    if (kind == "parent-removed")
    {
        Visual2DCanvas canvas;
        Visual2DNode& parent = canvas.Root().CreateChild("parent");
        [[maybe_unused]] const Borrowed<Visual2DNode> borrow(parent.CreateChild("leaf"));
        static_cast<void>(canvas.RemoveNode(parent.Id()));
        return 0;
    }
    if (kind == "node-deferred")
    {
        Visual2DCanvas canvas;
        Visual2DNode& node = canvas.Root().CreateChild("deferred");
        [[maybe_unused]] const Borrowed<Visual2DNode> borrow(node);
        node.AddComponent<OnUpdate>([&canvas](Visual2DNode& owner) {
            static_cast<void>(canvas.RemoveNode(owner.Id()));
        });
        canvas.Update(0.01);
        return 0;
    }
    if (kind == "id-source-destroyed")
    {
        auto ids = std::make_unique<NodeIdSource>();
        Visual2DNode node(*ids, "orphan");
        static_cast<void>(node.CreateChild("child"));
        ids.reset();
        return 0;
    }
    if (kind == "canvas-destroyed")
    {
        auto canvas = std::make_unique<Visual2DCanvas>();
        [[maybe_unused]] const Borrowed<Visual2DCanvas> borrow(*canvas);
        canvas.reset();
        return 0;
    }
    std::cerr << "Unknown borrow violation: " << kind << '\n';
    return 2;
}

int TestBorrowed()
{
    failureCount = 0;
    TestCounts();
    TestRelocation();
    TestThreads();
    TestManyTargets();
    TestEngineTargets();
    TestNodeIdSource();
    TestManyNodes();
    TestViolations();
    if (failureCount == 0)
        std::cout << "Borrowed tests passed (" << (ChecksBorrows ? "checked" : "unchecked") << ").\n";
    return failureCount == 0 ? 0 : 1;
}

#include "BorrowedTests.h"
#include "PhantomCore.h"

#include <Windows.h>

#include <chrono>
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
    constexpr DWORD ChildWaitMilliseconds = 60000;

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

    struct ChildResult
    {
        DWORD exitCode{};
        std::string errors;
    };

    // Runs this executable with --borrow-violation kind and collects what it wrote to stderr.
    std::optional<ChildResult> RunChild(const std::string_view kind)
    {
        SECURITY_ATTRIBUTES inherit{static_cast<DWORD>(sizeof(SECURITY_ATTRIBUTES)), nullptr, TRUE};
        HANDLE readEnd{};
        HANDLE writeEnd{};
        if (!CreatePipe(&readEnd, &writeEnd, &inherit, 0))
            return std::nullopt;
        const std::unique_ptr<void, decltype(&CloseHandle)> reader(readEnd, &CloseHandle);
        std::unique_ptr<void, decltype(&CloseHandle)> writer(writeEnd, &CloseHandle);
        SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
        wchar_t executable[MAX_PATH]{};
        GetModuleFileNameW(nullptr, executable, MAX_PATH);
        std::wstring command = L"\"" + std::wstring(executable) + L"\" --borrow-violation " +
                               std::wstring(kind.begin(), kind.end());
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdError = writeEnd;
        startup.hStdOutput = writeEnd;
        startup.hStdInput = nullptr;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                            &startup, &process))
            return std::nullopt;
        const std::unique_ptr<void, decltype(&CloseHandle)> processHandle(process.hProcess, &CloseHandle);
        const std::unique_ptr<void, decltype(&CloseHandle)> threadHandle(process.hThread, &CloseHandle);
        // The child holds its own copy; closing ours lets ReadFile see the end once the child is gone.
        writer.reset();
        ChildResult result;
        char buffer[4096]{};
        DWORD read = 0;
        while (ReadFile(readEnd, buffer, sizeof(buffer), &read, nullptr) && read > 0)
            result.errors.append(buffer, read);
        if (WaitForSingleObject(process.hProcess, ChildWaitMilliseconds) != WAIT_OBJECT_0)
        {
            TerminateProcess(process.hProcess, 99);
            return std::nullopt;
        }
        GetExitCodeProcess(process.hProcess, &result.exitCode);
        return result;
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
        };
        for (const auto& violation : Violations)
        {
            const bool stops = ChecksBorrows && !violation.expected.empty();
            if (!stops && !violation.runsWithoutChecks)
                continue;
            const std::string kind(violation.kind);
            const auto child = RunChild(violation.kind);
            if (!child)
            {
                Check(false, kind + ": the child did not run or did not end in time.");
                continue;
            }
            Check(stops == (child->exitCode != 0), kind + ": exit code " + std::to_string(child->exitCode) + ".");
            if (!stops)
                continue;
            const bool named = child->errors.find(violation.expected) != std::string::npos;
            Check(named && child->errors.find(violation.secondExpected) != std::string::npos,
                  kind + ": the report names the object and the borrow: " + child->errors);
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
    TestViolations();
    if (failureCount == 0)
        std::cout << "Borrowed tests passed (" << (ChecksBorrows ? "checked" : "unchecked") << ").\n";
    return failureCount == 0 ? 0 : 1;
}

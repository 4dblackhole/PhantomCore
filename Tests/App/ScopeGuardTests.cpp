#include "ScopeGuardTests.h"
#include "PhantomCore.h"

#include <iostream>
#include <list>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace PhantomCore;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    // Records its name when it ends, to show where the guard's undo action runs among the scope's objects.
    class Marker final
    {
    public:
        Marker(std::vector<std::string>& trace, std::string name) : trace_(trace), name_(std::move(name))
        {
        }
        Marker(const Marker&) = delete;
        Marker& operator=(const Marker&) = delete;
        ~Marker()
        {
            trace_.push_back(name_);
        }

    private:
        std::vector<std::string>& trace_;
        std::string name_;
    };

    // Starts the way the engine's Initialize functions do: a step that fails part-way is undone, then the failure
    // goes on. failAt names the step that throws (0 for none); returnEarly leaves after the first step instead.
    void Start(std::vector<std::string>& trace, const int failAt, const bool returnEarly)
    {
        const Marker service{trace, "service"};
        ScopeGuard undo{[&trace]() noexcept { trace.push_back("undo"); }};
        const Marker step{trace, "step"};
        if (failAt == 1)
            throw std::runtime_error("injected failure");
        if (returnEarly)
            return;
        if (failAt == 2)
            throw std::runtime_error("injected failure");
        undo.Dismiss();
    }

    // The text layout cache's insertion: an entry in the map, then its place in the recency list. A failure
    // between the two removes the entry, so the map never holds an entry the list does not.
    void Insert(std::map<std::string, int>& cache, std::list<std::string>& recency, const std::string& key,
                const bool failRecency)
    {
        const auto inserted = cache.emplace(key, 0).first;
        ScopeGuard undoEntry{[&cache, inserted]() noexcept { cache.erase(inserted); }};
        if (failRecency)
            throw std::runtime_error("injected recency failure");
        recency.push_front(key);
        undoEntry.Dismiss();
    }

    bool Throws(const auto& call)
    {
        try
        {
            call();
        }
        catch (const std::runtime_error&)
        {
            return true;
        }
        return false;
    }
}

int TestScopeGuard()
{
    failureCount = 0;
    std::vector<std::string> trace;
    Start(trace, 0, false);
    Check(trace == std::vector<std::string>{"step", "service"}, "A finished start keeps what it made.");

    trace.clear();
    Check(Throws([&] { Start(trace, 1, false); }), "The failure goes on past the guard.");
    Check(trace == std::vector<std::string>{"step", "undo", "service"},
          "A failure undoes the start once, after later objects end and before earlier ones.");

    trace.clear();
    Check(Throws([&] { Start(trace, 2, false); }), "A later failure goes on too.");
    Check(trace == std::vector<std::string>{"step", "undo", "service"}, "A later failure undoes the start once.");

    trace.clear();
    Start(trace, 0, true);
    Check(trace == std::vector<std::string>{"step", "undo", "service"}, "An early return undoes the start.");

    std::map<std::string, int> cache;
    std::list<std::string> recency;
    Insert(cache, recency, "kept", false);
    Check(Throws([&] { Insert(cache, recency, "dropped", true); }), "The cache failure goes on.");
    Check(cache.size() == 1 && cache.contains("kept") && recency.size() == 1,
          "A failed recency insertion removes its cache entry and keeps the earlier one.");
    Insert(cache, recency, "dropped", false);
    Check(cache.size() == 2 && recency.size() == 2, "The same key goes in once the step succeeds.");

    if (failureCount == 0)
        std::cout << "Scope guard: undo on throw and early return, none after Dismiss, cache rollback passed.\n";
    return failureCount;
}

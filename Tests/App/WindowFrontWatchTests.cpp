#include "WindowFrontWatchTests.h"
#include "PhantomCore.h"

#include <iostream>
#include <string_view>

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
} // namespace

int TestWindowFrontWatch()
{
    failureCount = 0;
    WindowFrontWatch watch;
    Check(!watch.Observe(false) && !watch.Observe(false), "A window that stays in front never comes back.");
    Check(!watch.Observe(true) && !watch.Observe(true), "Going to the background is not a return.");
    Check(watch.Observe(false), "The first pass in front after the background is the return.");
    Check(!watch.Observe(false), "Only the first pass after it.");
    // Short stretches, as quick Alt+Tab presses give: one return each, however many passes each lasts.
    int returns = 0;
    for (int round = 0; round < 200; ++round)
    {
        for (int pass = 0; pass < round % 3 + 1; ++pass)
            returns += watch.Observe(true) ? 1 : 0;
        for (int pass = 0; pass < round % 4 + 1; ++pass)
            returns += watch.Observe(false) ? 1 : 0;
    }
    Check(returns == 200, "200 trips to the background give 200 returns.");
    return failureCount;
}

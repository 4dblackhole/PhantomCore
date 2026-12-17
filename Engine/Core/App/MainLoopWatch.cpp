#include "App/MainLoopWatch.h"

#include <chrono>
#include <stdexcept>

namespace PhantomCore
{
namespace
{
    // The stall is measured in looks at the counter, not in clock time, so a
    // PC that slept does not come back with a stall it never had.
    constexpr DWORD LookMilliseconds = 250;
    constexpr UINT WindowAnswerMilliseconds = 500;
}

MainLoopWatch::MainLoopWatch(const HWND window, const std::optional<double> stallSeconds,
                             IEngineDiagnosticSink* sink)
    : window_(window), stallSeconds_(stallSeconds.value_or(0.0)), sink_(sink),
      watchedThreadId_(GetCurrentThreadId())
{
    const bool watches = stallSeconds.has_value() && *stallSeconds > 0.0;
    if (sink_ == nullptr || !watches)
        return;
    stopEvent_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (stopEvent_ == nullptr)
        // style-allow(throw): no event object left for the watch is a real error; the engine's start reports it.
        throw std::runtime_error("CreateEventW failed for the main loop watch.");
    // If the thread cannot start, unwinding closes the event.
    thread_ = std::thread([this] { Watch(); });
}

MainLoopWatch::~MainLoopWatch()
{
    if (stopEvent_ == nullptr)
        return;
    SetEvent(stopEvent_.get());
    thread_.join();
}

// The window's own loops (moving, sizing, a menu, a modal dialog) hold the
// main loop for as long as the user likes while still answering messages. A
// thread that is really stuck answers nothing.
bool MainLoopWatch::WindowLoopRuns() const noexcept
{
    if (window_ == nullptr)
        return false;
    DWORD_PTR answer = 0;
    return SendMessageTimeoutW(window_, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, WindowAnswerMilliseconds, &answer) != 0;
}

void MainLoopWatch::Watch() noexcept
{
    std::uint64_t seen = passes_.load(std::memory_order_relaxed);
    double stillSeconds = 0.0;
    bool reported = false;
    while (WaitForSingleObject(stopEvent_.get(), LookMilliseconds) == WAIT_TIMEOUT)
    {
        const std::uint64_t passes = passes_.load(std::memory_order_relaxed);
        if (passes != seen)
        {
            if (reported)
                sink_->OnMainLoopResumed(stillSeconds);
            seen = passes;
            stillSeconds = 0.0;
            reported = false;
            continue;
        }

        stillSeconds += LookMilliseconds / 1000.0;
        if (reported || stillSeconds < stallSeconds_)
            continue;
        // A breakpoint stops the loop on purpose.
        if (IsDebuggerPresent())
            continue;
        // A window loop is the user's doing. Asking a stuck window takes as long as the answer is waited for,
        // and the loop stood still for that time too.
        const auto asked = std::chrono::steady_clock::now();
        const bool windowLoop = WindowLoopRuns();
        stillSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count();
        if (windowLoop)
            continue;
        reported = true;
        sink_->OnMainLoopStalled({stillSeconds, watchedThreadId_, passes});
    }
}

} // namespace PhantomCore

#pragma once

// App feature: notices a main loop that stopped finishing passes. The loop
// counts its passes; a thread of this class looks at the count a few times a
// second and tells the diagnostic sink when it stands still for too long.

#include "Diagnostics/EngineDiagnostics.h"
#include "System/Borrowed.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <type_traits>

namespace PhantomCore
{
class MainLoopWatch final
{
public:
    // Watches the thread that constructs it, which must own window. Does
    // nothing when stallSeconds is empty, zero or less (Run passes none
    // when the Client gives no sink).
    MainLoopWatch(HWND window, std::optional<double> stallSeconds, IEngineDiagnosticSink& sink);
    ~MainLoopWatch();

    MainLoopWatch(const MainLoopWatch&) = delete;
    MainLoopWatch& operator=(const MainLoopWatch&) = delete;

    // Once per pass, from the watched thread. It is the only writer, so a
    // plain store is enough and the pass pays no locked instruction.
    void Beat() noexcept
    {
        passes_.store(passes_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }

private:
    struct HandleCloser
    {
        void operator()(HANDLE handle) const noexcept
        {
            CloseHandle(handle);
        }
    };

    void Watch() noexcept;
    [[nodiscard]] bool WindowLoopRuns() const noexcept;

    std::atomic<std::uint64_t> passes_{};
    // Borrowed for the watch thread. RunMainLoop keeps this watch as a local, so Run's window and the sink
    // (EngineDiagnosticsConfig::sink must outlive Run; Run's own null sink is declared before everything) outlive it.
    const HWND window_;
    // Read only by the watch thread, which runs only for a positive limit.
    const double stallSeconds_;
    // Not owned: the sink outlives Run, as said above.
    Borrowed<IEngineDiagnosticSink> sink_;
    const DWORD watchedThreadId_;
    // Declared before thread_, so it is closed only after the destructor has joined the thread.
    std::unique_ptr<std::remove_pointer_t<HANDLE>, HandleCloser> stopEvent_;
    // Runs Watch on this object; the destructor joins it before any member is destroyed.
    std::thread thread_;
};

} // namespace PhantomCore

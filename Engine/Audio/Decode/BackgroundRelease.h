#pragma once

#include "System/Borrowed.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace PhantomCore
{
// Destroys what it is given on its own thread. Giving back hundreds of megabytes takes the system tens of
// milliseconds, which the thread that draws the game must not wait for.
class BackgroundRelease final
{
public:
    BackgroundRelease();
    // Destroys what is still waiting first.
    ~BackgroundRelease();
    BackgroundRelease(const BackgroundRelease&) = delete;
    BackgroundRelease& operator=(const BackgroundRelease&) = delete;

    // Waits until every value taken before this call is destroyed (a caller that needs what they held let go now,
    // such as a file a released sound read).
    void WaitUntilIdle();
    // Takes the value. No memory to remember it ends the process (noexcept: std::terminate, then the crash dump).
    template <class Value> void Take(Value value) noexcept
    {
        Add(std::make_unique<Held<Value>>(std::move(value)));
    }
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

private:
    struct IHeld
    {
        virtual ~IHeld() = default;
    };
    template <class Value> struct Held final : IHeld
    {
        explicit Held(Value&& taken) : value(std::move(taken)) {}
        Value value;
    };
    void Add(std::unique_ptr<IHeld> held);
    void Run(const std::stop_token& stop);

    std::mutex mutex_;
    std::condition_variable_any added_;
    // Signalled each time the thread finishes destroying what it took.
    std::condition_variable idle_;
    std::vector<std::unique_ptr<IHeld>> waiting_;
    // The thread is destroying values it took (no longer in waiting_).
    bool releasing_{};
    // Declared after everything it uses, so it stops before they go.
    std::jthread worker_;
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

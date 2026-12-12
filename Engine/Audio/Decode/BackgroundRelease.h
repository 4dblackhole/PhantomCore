#pragma once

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
    // Takes the value. When there is no memory to remember it, it is destroyed at once, here.
    template <class Value> void Take(Value value) noexcept
    {
        try
        {
            Add(std::make_unique<Held<Value>>(std::move(value)));
        }
        catch (...) // style-allow(catch): out of memory only; the value is destroyed as this returns
        {
        }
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
    // Declared last: it uses everything above, so it stops first.
    std::jthread worker_;
};

} // namespace PhantomCore

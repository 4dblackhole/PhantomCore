#include "BackgroundRelease.h"

namespace PhantomCore
{
BackgroundRelease::BackgroundRelease() : worker_([this](const std::stop_token& stop) { Run(stop); })
{
}

BackgroundRelease::~BackgroundRelease() = default;

void BackgroundRelease::Add(std::unique_ptr<IHeld> held)
{
    {
        const std::lock_guard lock(mutex_);
        waiting_.push_back(std::move(held));
    }
    added_.notify_one();
}

void BackgroundRelease::WaitUntilIdle()
{
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this] { return waiting_.empty() && !releasing_; });
}

void BackgroundRelease::Run(const std::stop_token& stop)
{
    while (!stop.stop_requested())
    {
        std::vector<std::unique_ptr<IHeld>> taken;
        {
            std::unique_lock lock(mutex_);
            added_.wait(lock, stop, [this] { return !waiting_.empty(); });
            taken.swap(waiting_);
            releasing_ = !taken.empty();
        }
        // Destroyed here, without the lock.
        taken.clear();
        {
            const std::lock_guard lock(mutex_);
            releasing_ = false;
        }
        idle_.notify_all();
    }
}

} // namespace PhantomCore

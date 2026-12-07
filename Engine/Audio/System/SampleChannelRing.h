#pragma once

#include <array>
#include <concepts>
#include <cstddef>
#include <optional>

namespace PhantomCore
{
// How many native channels one sample voice sounds at once, as a swap chain's buffer count: each restart starts on
// the next slot, round robin, and stops what that slot still played (the oldest start).
inline constexpr std::size_t SampleChannelRingSize = 2;
static_assert(SampleChannelRingSize >= 1, "A ring holds at least the newest start's channel.");

// One call on a native channel handle: error is the backend's own code when a live channel refused the call. A channel
// that had already ended (released or stolen by the backend) is not a failure, since nothing is left to control: the
// handle reports no error, and only those backend codes are mapped that way.
struct SampleChannelResult
{
    std::optional<int> error;
};

// What SampleChannelRing needs from a channel handle. A default handle holds no channel: it is neither playing nor
// paused and every call on it succeeds doing nothing. The handle borrows the channel; the backend owns it and releases
// it when it ends.
template <typename Channel>
concept SampleChannel = std::semiregular<Channel> && requires(Channel channel, const Channel& held, bool paused,
                                                              float value) {
    { held.IsPlaying() } noexcept -> std::same_as<bool>;
    { held.IsPaused() } noexcept -> std::same_as<bool>;
    { channel.Stop() } noexcept -> std::same_as<SampleChannelResult>;
    { channel.SetPaused(paused) } noexcept -> std::same_as<SampleChannelResult>;
    { channel.SetVolume(value) } noexcept -> std::same_as<SampleChannelResult>;
    { channel.SetPitch(value) } noexcept -> std::same_as<SampleChannelResult>;
};

// The native channels of one sample voice: SampleChannelRingSize slots and the index of the next one. Start puts a
// new channel in the next slot after stopping that slot's earlier channel, so an earlier start's tail goes on while
// the slots last. A paused earlier channel is stopped too: its tail was cut off, and resuming it later would replay
// the stale rest. Stop, pause, volume and pitch reach every slot; nobody else touches the channels. Destroying the
// ring stops them (RAII). The ring starts what it is given: merging two starts of one sound in one mixer period is
// the caller's rule.
template <SampleChannel Channel>
class SampleChannelRing final
{
public:
    SampleChannelRing() = default;
    // A ring whose first slot holds a channel already started.
    explicit SampleChannelRing(Channel first) noexcept
    {
        slots_[0] = first;
        next_ = 1 % SampleChannelRingSize;
    }
    ~SampleChannelRing() { static_cast<void>(Stop()); }
    SampleChannelRing(const SampleChannelRing&) = delete;
    SampleChannelRing& operator=(const SampleChannelRing&) = delete;
    SampleChannelRing(SampleChannelRing&&) = delete;
    SampleChannelRing& operator=(SampleChannelRing&&) = delete;

    // Puts a started channel in the next slot and makes it the newest. The slot's earlier channel and every paused
    // earlier channel are stopped first. When a live channel refuses to stop, the backend code is returned and the new
    // channel is not put in, so the caller stops it instead; channels already stopped stay stopped.
    [[nodiscard]] std::optional<int> Start(Channel started) noexcept
    {
        // Always next_ itself; the modulo states the bound for code analysis.
        const std::size_t next = next_ % SampleChannelRingSize;
        for (std::size_t slot = 0; slot < SampleChannelRingSize; ++slot)
        {
            if (slot != next && !slots_[slot].IsPaused())
                continue;
            const SampleChannelResult stopped = slots_[slot].Stop();
            if (stopped.error)
                return stopped.error;
        }
        slots_[next] = started;
        newest_ = next;
        next_ = (next + 1) % SampleChannelRingSize;
        return std::nullopt;
    }

    // Each call reaches every slot; the first backend code of a live channel that refused it is returned.
    [[nodiscard]] std::optional<int> Stop() noexcept
    {
        return ForEach([](Channel& channel) noexcept { return channel.Stop(); });
    }
    [[nodiscard]] std::optional<int> SetPaused(const bool paused) noexcept
    {
        return ForEach([paused](Channel& channel) noexcept { return channel.SetPaused(paused); });
    }
    [[nodiscard]] std::optional<int> SetVolume(const float volume) noexcept
    {
        return ForEach([volume](Channel& channel) noexcept { return channel.SetVolume(volume); });
    }
    [[nodiscard]] std::optional<int> SetPitch(const float pitch) noexcept
    {
        return ForEach([pitch](Channel& channel) noexcept { return channel.SetPitch(pitch); });
    }
    // Pauses or resumes every slot but the newest, whose start may still be held paused for a pending seek.
    [[nodiscard]] std::optional<int> SetEarlierPaused(const bool paused) noexcept
    {
        std::optional<int> firstError;
        for (std::size_t slot = 0; slot < SampleChannelRingSize; ++slot)
        {
            if (slot == newest_)
                continue;
            const SampleChannelResult result = slots_[slot].SetPaused(paused);
            if (!firstError)
                firstError = result.error;
        }
        return firstError;
    }

    // The newest start's channel, for what only the newest start takes (DSP delay, seeking, preparation).
    // Borrowed: valid until the ring's next Start or its destruction.
    [[nodiscard]] Channel& Newest() noexcept { return slots_[newest_]; }
    [[nodiscard]] const Channel& Newest() const noexcept { return slots_[newest_]; }

    [[nodiscard]] std::size_t SoundingCount() const noexcept
    {
        std::size_t sounding = 0;
        for (const Channel& channel : slots_)
            sounding += channel.IsPlaying() ? 1 : 0;
        return sounding;
    }
    [[nodiscard]] bool IsPlaying() const noexcept { return SoundingCount() != 0; }

private:
    template <typename Call>
    [[nodiscard]] std::optional<int> ForEach(const Call& call) noexcept
    {
        std::optional<int> firstError;
        for (Channel& channel : slots_)
        {
            const SampleChannelResult result = call(channel);
            if (!firstError)
                firstError = result.error;
        }
        return firstError;
    }

    std::array<Channel, SampleChannelRingSize> slots_{};
    std::size_t newest_{};
    std::size_t next_{};
};
} // namespace PhantomCore

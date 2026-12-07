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

// One call on a native channel handle. A channel that had already ended (released or stolen by the backend) is not
// a failure: there is nothing left to control. error is the backend's own code when a live channel refused the call.
struct SampleChannelResult
{
    bool ended{};
    std::optional<int> error;
};

// What SampleChannelRing needs from a channel handle. A default handle holds no channel: it is not playing and every
// call on it reports ended. The handle borrows the channel; the backend owns it and releases it when it ends.
template <typename Channel>
concept SampleChannel = std::semiregular<Channel> && requires(Channel channel, const Channel& held, bool paused,
                                                              float value) {
    { held.IsPlaying() } noexcept -> std::same_as<bool>;
    { channel.Stop() } noexcept -> std::same_as<SampleChannelResult>;
    { channel.SetPaused(paused) } noexcept -> std::same_as<SampleChannelResult>;
    { channel.SetVolume(value) } noexcept -> std::same_as<SampleChannelResult>;
    { channel.SetPitch(value) } noexcept -> std::same_as<SampleChannelResult>;
};

// The native channels of one sample voice: SampleChannelRingSize slots and the index of the next one. Start puts a
// new channel in the next slot after stopping that slot's earlier channel, so an earlier start's tail goes on while
// the slots last. Stop, pause, volume and pitch reach every slot; nobody else touches the channels. Destroying the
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

    // Puts a started channel in the next slot and makes it the newest. The slot's earlier channel is stopped first;
    // when that live channel refuses to stop, the ring is left as it was and the backend code is returned, so the
    // caller stops the new channel instead.
    [[nodiscard]] std::optional<int> Start(Channel started) noexcept
    {
        const SampleChannelResult stopped = slots_[next_].Stop();
        if (stopped.error)
            return stopped.error;
        slots_[next_] = started;
        newest_ = next_;
        next_ = (next_ + 1) % SampleChannelRingSize;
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

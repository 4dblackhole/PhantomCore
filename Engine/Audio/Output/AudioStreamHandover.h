#pragma once
// Audio feature: the time between two streams of one timeline.

#include "Output/AudioOutput.h"

#include <cstdint>

namespace PhantomCore
{
// An output counts the device time that passes between its own blocks (AudioOutputBlock::skippedFrames), but a
// stream that starts after another stopped cannot know what that one played last: closing a device and opening the
// next takes time, and a lost device was silent before anyone noticed. Whoever keeps one timeline across the streams
// (the mixer backend) keeps one of these. It notes every block, and gives the first block of the next stream the
// frames nobody heard in between, so what is heard after the change is what would have been heard at that time had
// the stream gone on. A block is heard its latencyFrames after it was asked for (performanceCounterTicks); what the
// stream before had handed over but not played yet when it stopped is counted as played.
//
// Begin and Forget are called while no stream renders; Take on the thread that renders.
class AudioStreamHandover final
{
public:
    // The timeline starts over (the mixer was configured anew): the next stream continues nothing.
    void Forget() noexcept
    {
        hasBlock_ = false;
        pending_ = false;
    }

    // A stream is about to start. `realTime` is AudioOutputStream::realTime: a stream that follows no clock neither
    // continues the one before nor is continued by the next.
    void Begin(const int sampleRate, const std::int64_t ticksPerSecond, const bool realTime) noexcept
    {
        sampleRate_ = sampleRate;
        ticksPerSecond_ = ticksPerSecond;
        realTime_ = realTime;
        hasBlock_ = hasBlock_ && realTime;
        pending_ = hasBlock_;
    }

    // Frames to add to this block's skippedFrames: those nobody heard since the stream before, for the first block
    // of a stream that continues one, and 0 for every other block. Notes the block.
    [[nodiscard]] std::uint64_t Take(const AudioOutputBlock& block) noexcept
    {
        if (!realTime_)
            return 0;
        const std::uint64_t unheard = pending_ ? FramesUnheard(block) : 0;
        lastTicks_ = block.performanceCounterTicks;
        lastEndsAfter_ = static_cast<std::uint64_t>(block.latencyFrames) + block.frames;
        hasBlock_ = true;
        pending_ = false;
        return unheard;
    }

private:
    // Frames between the moment the last noted block would have ended at the speaker and the moment this block's
    // first frame gets there.
    [[nodiscard]] std::uint64_t FramesUnheard(const AudioOutputBlock& block) const noexcept
    {
        if (block.performanceCounterTicks <= lastTicks_ || ticksPerSecond_ <= 0)
            return 0;
        const auto elapsed = static_cast<std::uint64_t>(block.performanceCounterTicks - lastTicks_);
        const std::uint64_t seconds = elapsed / static_cast<std::uint64_t>(ticksPerSecond_);
        const std::uint64_t rest = elapsed % static_cast<std::uint64_t>(ticksPerSecond_);
        const auto rate = static_cast<std::uint64_t>(sampleRate_);
        const std::uint64_t heardAfter = seconds * rate + rest * rate / static_cast<std::uint64_t>(ticksPerSecond_) + block.latencyFrames;
        return heardAfter > lastEndsAfter_ ? heardAfter - lastEndsAfter_ : 0;
    }

    int sampleRate_{};
    std::int64_t ticksPerSecond_{};
    bool realTime_{};
    // A block of a real-time stream was noted since the timeline last broke.
    bool hasBlock_{};
    // The next block is the first of a stream that continues another.
    bool pending_{};
    // When the last noted block was asked for, and how many frames after that its last frame is played.
    std::int64_t lastTicks_{};
    std::uint64_t lastEndsAfter_{};
};
} // namespace PhantomCore

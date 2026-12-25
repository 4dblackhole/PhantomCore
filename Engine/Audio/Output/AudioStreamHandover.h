#pragma once
// Audio feature: one timeline heard at the same time across the streams that play it.

#include "Output/AudioOutput.h"

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstdlib>

namespace PhantomCore
{
// What a block owes the timeline before and while it is mixed. A block that is held skips nothing: frames to skip
// and frames to wait undo each other first.
struct AudioStreamJoin
{
    // Frames to move the timeline on before the block is mixed, in place of the block's own skippedFrames: those,
    // and the frames nobody heard since the stream before.
    std::uint64_t skippedFrames{};
    // Frames of silence at the head of the block, during which the timeline stands still: the stream would play
    // them before their time.
    std::uint32_t heldFrames{};
};

// The frame at clock C of a timeline is heard at one moment of the system clock, and that must not change when the
// stream that plays the timeline does: whatever was scheduled by the clock (a chart that runs on the system clock)
// stays with the sound. A block is heard its latencyFrames after it was asked for (performanceCounterTicks), so
// every block says where the timeline is heard: that is the line kept here, in frames of system time less the clock.
//
// An output counts the device time that passes between its own blocks (AudioOutputBlock::skippedFrames), but a
// stream that starts after another stopped cannot know where that one was: closing a device and opening the next
// takes time, a lost device was silent before anyone noticed, and what a stream had mixed ahead into its buffer when
// it was closed was never heard. Whoever keeps one timeline across the streams (the mixer backend) keeps one of
// these and asks it about every block. The first block of a stream that continues another is set on the line:
// - late (time passed that nobody heard): the timeline skips the frames, as an output's own standstill does;
// - early (the stream before had mixed further than it played): the block starts with silence and the timeline
//   waits, so the frames that follow are heard when they are due.
// A stream's first blocks may tell their latency by a guess (a device says how long it takes only once it plays).
// So the line is kept as it was for a quarter of a second, then the stream is set on it once more; what it is off by
// then is made up for when it is more than half a millisecond and remembered when it is less, so nothing adds up
// over many streams. From there the line follows what the stream's blocks say, smoothed: a device's clock is not the
// system's, and over a long stream they part.
//
// Begin and Forget are called while no stream renders; Take on the thread that renders.
class AudioStreamHandover final
{
public:
    // The timeline starts over (the mixer was configured anew): the next stream continues nothing.
    void Forget() noexcept
    {
        hasLine_ = false;
        checksLeft_ = 0;
        hold_ = 0;
    }

    // A stream is about to start. `realTime` is AudioOutputStream::realTime: a stream that follows no clock neither
    // continues the one before nor is continued by the next.
    void Begin(const int sampleRate, const std::int64_t ticksPerSecond, const bool realTime) noexcept
    {
        sampleRate_ = sampleRate;
        ticksPerSecond_ = ticksPerSecond;
        realTime_ = realTime;
        hasLine_ = hasLine_ && realTime;
        // On the line with its first block, and once more when its latency can be trusted.
        checksLeft_ = hasLine_ ? JoinChecks : 0;
        checkAt_ = 0;
        streamFrames_ = 0;
        hold_ = 0;
        off_ = 0;
    }

    // What the block owes. `clock` is the timeline's clock before the block is mixed.
    [[nodiscard]] AudioStreamJoin Take(const AudioOutputBlock& block, const std::uint64_t clock) noexcept
    {
        if (!realTime_ || ticksPerSecond_ <= 0)
            return AudioStreamJoin{.skippedFrames = block.skippedFrames, .heldFrames = 0};
        std::uint64_t skipped = block.skippedFrames;
        EndWaitBy(skipped);

        const bool check = checksLeft_ > 0 && hold_ == 0 && streamFrames_ >= checkAt_;
        if (check)
        {
            // Frames by which the block is heard after the line says (positive) or before it.
            const std::int64_t late = std::llround(Line(block, clock + skipped) - line_);
            const bool joins = checksLeft_ == JoinChecks;
            const bool makeUp = joins || std::abs(late) > sampleRate_ / SettleToleranceDivisor;
            off_ = makeUp ? 0 : late;
            if (makeUp)
            {
                skipped += late > 0 ? static_cast<std::uint64_t>(late) : 0;
                hold_ = late < 0 ? std::min(static_cast<std::uint64_t>(-late), LongestWaitSeconds * static_cast<std::uint64_t>(sampleRate_)) : 0;
                // `late` counted on the block's own skipped frames; a wait takes them back first.
                EndWaitBy(skipped);
            }
            --checksLeft_;
            checkAt_ = streamFrames_ + static_cast<std::uint64_t>(sampleRate_ / SettleDivisor);
        }

        const std::uint32_t held = static_cast<std::uint32_t>(std::min<std::uint64_t>(hold_, block.frames));
        hold_ -= held;
        streamFrames_ += block.frames;
        // A stream that is on the line and settled says where the line is.
        if (checksLeft_ == 0 && hold_ == 0 && held == 0)
        {
            const double said = Line(block, clock + skipped) - static_cast<double>(off_);
            line_ = hasLine_ ? line_ + (said - line_) * LineWeight : said;
            hasLine_ = true;
        }
        return AudioStreamJoin{.skippedFrames = skipped, .heldFrames = held};
    }

    // How often a stream that continues another is set on the line: with its first block, and once it settled.
    static constexpr int JoinChecks = 2;
    // A quarter of a second: by then a device that plays has said how long it takes.
    static constexpr int SettleDivisor = 4;
    // Half a millisecond: a settled stream this near the line is left as it is.
    static constexpr int SettleToleranceDivisor = 2000;
    // What one block says moves the line by an eighth: a block that was timed badly does not.
    static constexpr double LineWeight = 0.125;
    // No stream mixes further ahead than this; a wait that came out longer would be a broken clock.
    static constexpr std::uint64_t LongestWaitSeconds = 2;

private:
    // Device time that passed unheard and a wait that is owed undo each other: skipping the one while holding the
    // other would move the timeline twice.
    void EndWaitBy(std::uint64_t& skipped) noexcept
    {
        const std::uint64_t both = std::min(skipped, hold_);
        skipped -= both;
        hold_ -= both;
    }

    // Where the block says the timeline is heard: when its first frame is heard, in frames of system time, less
    // the clock of that frame.
    [[nodiscard]] double Line(const AudioOutputBlock& block, const std::uint64_t clock) const noexcept
    {
        const std::int64_t rate = sampleRate_;
        const std::int64_t seconds = block.performanceCounterTicks / ticksPerSecond_;
        const std::int64_t rest = block.performanceCounterTicks % ticksPerSecond_;
        const std::int64_t heard = seconds * rate + rest * rate / ticksPerSecond_ + block.latencyFrames;
        return static_cast<double>(heard - static_cast<std::int64_t>(clock));
    }

    int sampleRate_{};
    std::int64_t ticksPerSecond_{};
    bool realTime_{};
    // The line is known: a block of a real-time stream was taken since the timeline last broke.
    bool hasLine_{};
    // Frames of system time at which the timeline's clock 0 is heard.
    double line_{};
    // Frames by which this stream is heard after the line, left as they are because they are too few to make up for.
    std::int64_t off_{};
    // How often this stream is still to be set on the line, and after how many of its frames the next time.
    int checksLeft_{};
    std::uint64_t checkAt_{};
    // Frames this stream was asked for.
    std::uint64_t streamFrames_{};
    // Frames of silence still owed before the timeline goes on.
    std::uint64_t hold_{};
};
} // namespace PhantomCore

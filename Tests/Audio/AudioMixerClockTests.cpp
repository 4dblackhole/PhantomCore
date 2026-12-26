#include "AudioMixerClockTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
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

    constexpr int SampleRate = 48000;
    constexpr std::int64_t TicksPerSecond = 10'000'000;

    std::int64_t ToTicks(const double seconds)
    {
        return static_cast<std::int64_t>(std::llround(seconds * TicksPerSecond));
    }

    // A software mixer that wakes on a device period and mixes whole blocks
    // until it is a fixed amount ahead of the device's linear consumption.
    class SimulatedMixer
    {
    public:
        SimulatedMixer(const std::uint32_t blockLength, const double wakeSeconds)
            : blockLength_(blockLength), wakeSeconds_(wakeSeconds) {}

        [[nodiscard]] double NextWakeSeconds() const noexcept { return nextWake_; }
        [[nodiscard]] std::uint64_t Clock() const noexcept { return clock_; }
        // The clock stands still for this many frames of the device's time: what the device is given meanwhile
        // is not the mixer's (a stream that waits for its time plays silence).
        void StandStill(const std::uint32_t frames) noexcept { waited_ += frames; }

        void Wake(AudioMixerClockEstimator& estimator)
        {
            const double now = nextWake_;
            const double target = SampleRate * now + 2.0 * blockLength_ - static_cast<double>(waited_);
            int mixedBlocks = 0;
            while (static_cast<double>(clock_) < target)
            {
                clock_ += blockLength_;
                estimator.RecordMixedBlock(ToTicks(now + mixedBlocks * 20e-6), clock_);
                ++mixedBlocks;
            }
            ++wakeIndex_;
            nextWake_ = wakeIndex_ * wakeSeconds_ + NextJitterSeconds();
        }

    private:
        // Deterministic scheduling noise of up to +-0.4 ms around the
        // device-driven schedule, which itself does not drift.
        double NextJitterSeconds() noexcept
        {
            random_ = random_ * 1664525U + 1013904223U;
            return (static_cast<double>(random_ >> 8) / 16777216.0 - 0.5) * 0.8e-3;
        }

        std::uint32_t blockLength_{};
        double wakeSeconds_{};
        double nextWake_{};
        int wakeIndex_{};
        std::uint64_t clock_{};
        std::uint64_t waited_{};
        std::uint32_t random_{12345U};
    };

    struct ResidualRange
    {
        double minimum{1e300};
        double maximum{-1e300};
        double sum{};
        int count{};

        void Add(const double value)
        {
            minimum = std::min(minimum, value);
            maximum = std::max(maximum, value);
            sum += value;
            ++count;
        }
        [[nodiscard]] double WidthMilliseconds() const { return (maximum - minimum) * 1000.0 / SampleRate; }
        [[nodiscard]] double MeanMilliseconds() const { return sum / count * 1000.0 / SampleRate; }
    };

    struct ScenarioResult
    {
        ResidualRange raw;
        ResidualRange estimated;
        bool allSmoothed{true};
        bool monotonic{true};
    };

    // Runs the mixer for four seconds and, after a warm-up, compares raw and
    // estimated snapshots against the device's linear clock at query times
    // that are not commensurate with the wake period.
    ScenarioResult RunScenario(const std::uint32_t blockLength, const double wakeSeconds)
    {
        // The estimator holds a 16 KB ring, so keep it off the stack.
        const auto storage = std::make_unique<AudioMixerClockEstimator>();
        AudioMixerClockEstimator& estimator = *storage;
        estimator.Reset(SampleRate, TicksPerSecond);
        SimulatedMixer mixer(blockLength, wakeSeconds);
        ScenarioResult result;
        std::uint64_t previousEstimate = 0;
        for (double query = 0.0; query < 4.0; query += 0.000731)
        {
            while (mixer.NextWakeSeconds() <= query)
            {
                mixer.Wake(estimator);
            }
            const AudioMixerClockEstimate estimate =
                estimator.Estimate(ToTicks(query), mixer.Clock());
            result.monotonic = result.monotonic && estimate.dspClock >= previousEstimate;
            previousEstimate = estimate.dspClock;
            if (query < 1.5)
            {
                continue;
            }
            const double linear = SampleRate * query;
            result.raw.Add(static_cast<double>(mixer.Clock()) - linear);
            result.estimated.Add(static_cast<double>(estimate.dspClock) - linear);
            result.allSmoothed = result.allSmoothed && estimate.smoothed;
        }
        return result;
    }

    struct ScenarioLimits
    {
        double minimumRawWidthMilliseconds{};
        double maximumEstimatedWidthMilliseconds{};
        double maximumMeanShiftMilliseconds{};
    };

    void CheckScenario(
        const std::string_view name,
        const ScenarioResult& result,
        const ScenarioLimits& limits)
    {
        const double meanShift =
            result.estimated.MeanMilliseconds() - result.raw.MeanMilliseconds();
        std::cout << name << ": raw width " << result.raw.WidthMilliseconds()
                  << " ms, estimated width " << result.estimated.WidthMilliseconds()
                  << " ms, mean shift " << meanShift << " ms\n";
        Check(result.raw.WidthMilliseconds() >= limits.minimumRawWidthMilliseconds,
            "the simulated raw clock carries its block steps");
        Check(result.allSmoothed, "a warmed-up mixer history is used");
        Check(result.monotonic, "estimated clocks never decrease");
        Check(result.estimated.WidthMilliseconds() < limits.maximumEstimatedWidthMilliseconds,
            "estimated clock jitter stays within the scenario limit");
        Check(std::abs(meanShift) < limits.maximumMeanShiftMilliseconds,
            "the estimate stays near the mean of raw snapshots");
    }

    void TestFallbacks()
    {
        const auto storage = std::make_unique<AudioMixerClockEstimator>();
        AudioMixerClockEstimator& estimator = *storage;
        estimator.Reset(SampleRate, TicksPerSecond);
        Check(!estimator.Estimate(ToTicks(0.0), 777).smoothed &&
                estimator.Estimate(ToTicks(0.0), 777).dspClock == 777,
            "an empty history returns the raw clock");

        SimulatedMixer mixer(256, 0.01);
        while (mixer.NextWakeSeconds() < 0.1)
        {
            mixer.Wake(estimator);
        }
        const AudioMixerClockEstimate young =
            estimator.Estimate(ToTicks(0.1), mixer.Clock());
        Check(!young.smoothed && young.dspClock == mixer.Clock(),
            "a history shorter than the minimum window returns the raw clock");

        while (mixer.NextWakeSeconds() < 1.5)
        {
            mixer.Wake(estimator);
        }
        const double lastWake = mixer.NextWakeSeconds() - 0.01;
        const AudioMixerClockEstimate warm =
            estimator.Estimate(ToTicks(lastWake + 0.005), mixer.Clock());
        Check(warm.smoothed, "a warmed-up history is used");
        const AudioMixerClockEstimate stale =
            estimator.Estimate(ToTicks(lastWake + 0.5), mixer.Clock());
        Check(!stale.smoothed && stale.dspClock >= warm.dspClock,
            "a silent mixer falls back without moving backwards");

        const AudioMixerClockEstimate restarted =
            estimator.Estimate(ToTicks(lastWake + 0.5), 100);
        Check(restarted.dspClock == 100,
            "a raw clock far behind the floor restarts the floor");

        estimator.Reset(SampleRate, TicksPerSecond);
        const AudioMixerClockEstimate afterReset =
            estimator.Estimate(ToTicks(lastWake + 0.005), mixer.Clock());
        Check(!afterReset.smoothed && afterReset.dspClock == mixer.Clock(),
            "Reset discards earlier history and the floor");
    }

    // A clock that stood still is on another line of the system clock afterwards. The history from before would hold
    // the estimate on the old line for as long as it is remembered, so whoever makes the clock wait starts the
    // history over (the mixer backend does, after a stream waited for its time).
    void TestStandstill()
    {
        constexpr std::uint32_t BlockLength = 256;
        constexpr std::uint32_t Waited = 480;
        constexpr double WakeSeconds = 0.01;
        const auto storage = std::make_unique<AudioMixerClockEstimator>();
        AudioMixerClockEstimator& estimator = *storage;
        estimator.Reset(SampleRate, TicksPerSecond);
        SimulatedMixer mixer(BlockLength, WakeSeconds);
        // The estimate against the system clock, in frames, a while after the wake before `seconds`.
        const auto runTo = [&estimator, &mixer](const double seconds) {
            while (mixer.NextWakeSeconds() < seconds)
                mixer.Wake(estimator);
            const AudioMixerClockEstimate estimate = estimator.Estimate(ToTicks(seconds), mixer.Clock());
            Check(estimate.smoothed, "a warmed-up history is used around a standstill");
            return static_cast<double>(estimate.dspClock) - SampleRate * seconds;
        };
        const double before = runTo(1.0);
        mixer.StandStill(Waited);
        const double remembered = runTo(1.4);
        estimator.Reset(SampleRate, TicksPerSecond);
        const double startedOver = runTo(1.8);
        std::cout << "a clock that stood still for " << Waited << " frames: the estimate moved by " << remembered - before
                  << " frames with the history kept, by " << startedOver - before << " with the history started over\n";
        Check(std::abs(startedOver - before + Waited) < BlockLength / 4.0, "with the history started over the estimate is on the clock's new line");
        Check(std::abs(remembered - before) < BlockLength / 4.0, "with the history kept the estimate stays on the old line, ahead of the clock");
    }

    // Wakes on a device's period that mix just what the device played since, with a thread that is up to a fifth of the
    // period late: the clock stands at the target after every wake.
    ResidualRange RunPlayedFrames(const std::uint32_t periodFrames, const AudioMixerWakes wakes)
    {
        const auto storage = std::make_unique<AudioMixerClockEstimator>();
        AudioMixerClockEstimator& estimator = *storage;
        estimator.Reset(SampleRate, TicksPerSecond, wakes);
        const double period = static_cast<double>(periodFrames) / SampleRate;
        std::uint32_t random = 2463534242U;
        std::uint64_t clock = 0;
        double nextWake = 0.0;
        int wake = 0;
        ResidualRange difference;
        // Prompt wakes only: what a late one leaves the clock behind by is no part of the line.
        for (double query = 0.0; query < 4.0; query += 0.000731)
        {
            while (nextWake <= query)
            {
                clock += periodFrames;
                estimator.RecordMixedBlock(ToTicks(nextWake), clock);
                ++wake;
                random = random * 1664525U + 1013904223U;
                const double late = (random >> 8) % 4 == 0 ? static_cast<double>((random >> 12) % 1000) / 5000.0 : 0.0;
                nextWake = (wake + late) * period;
            }
            const AudioMixerClockEstimate estimate = estimator.Estimate(ToTicks(query), clock);
            // On the mean the clock stands half a period before what it is right after a prompt wake.
            const double mean = SampleRate * query + periodFrames / 2.0;
            if (query >= 1.5 && estimate.smoothed)
                difference.Add(static_cast<double>(estimate.dspClock) - mean);
        }
        return difference;
    }

    // A device held alone mixes exactly one block at every wake, as a shared one mixes what was played: the same
    // estimate. Taken for whole blocks, a sound played at once would be scheduled half a block late.
    static_assert(AudioMixerWakesOf(AudioOutputBackend::Wasapi) == AudioMixerWakes::PlayedFrames);
    static_assert(AudioMixerWakesOf(AudioOutputBackend::WasapiExclusive) == AudioMixerWakes::PlayedFrames);
    static_assert(AudioMixerWakesOf(AudioOutputBackend::NoSound) == AudioMixerWakes::WholeBlocks);
    static_assert(AudioMixerWakesOf(AudioOutputBackend::Offline) == AudioMixerWakes::WholeBlocks);

    void TestPlayedFrames()
    {
        // 144 frames is the shortest period a usual device takes when it is held alone (3 ms at 48 kHz).
        for (const std::uint32_t period : {128U, 144U, 256U, 441U, 480U, 1024U})
        {
            const ResidualRange exact = RunPlayedFrames(period, AudioMixerWakesOf(AudioOutputBackend::WasapiExclusive));
            const ResidualRange blocks = RunPlayedFrames(period, AudioMixerWakes::WholeBlocks);
            std::cout << "wakes that mix the " << period << " frames that were played: the estimate is " << exact.MeanMilliseconds()
                      << " ms from the clock's mean, " << exact.WidthMilliseconds() << " ms wide; taken for whole blocks "
                      << blocks.MeanMilliseconds() << " ms\n";
            Check(exact.count > 1000, "a warmed-up history is used");
            // Late wakes keep the clock standing a little longer than the half period says.
            Check(std::abs(exact.MeanMilliseconds()) < 0.1, "the estimate is the clock's mean whatever the period");
            Check(std::abs(blocks.MeanMilliseconds() - exact.MeanMilliseconds() + period * 500.0 / SampleRate) < 0.05,
                  "taken for whole blocks it would be half a block low");
        }
    }
}

int TestAudioMixerClockEstimator()
{
    failureCount = 0;
    // A shared-mode device period of 10 ms with 256-sample blocks mixes one
    // or two blocks per wake, like the measured WASAPI output. The wake
    // phase sweeps the block grid, so the old raw mean is kept.
    CheckScenario("10 ms wakes, 256-sample blocks", RunScenario(256, 0.010),
        ScenarioLimits{8.0, 1.0, 0.5});
    // Wakes locked exactly on block boundaries are the worst case: noise
    // decides whether each wake mixes early or late. The raw mean then
    // depends on that phase, and the estimate stays within half a block.
    constexpr double halfBlock256 = 128.0 * 1000.0 / SampleRate;
    constexpr double halfBlock1024 = 512.0 * 1000.0 / SampleRate;
    CheckScenario("per-block wakes, 256-sample blocks", RunScenario(256, 256.0 / SampleRate),
        ScenarioLimits{4.0, 1.0, halfBlock256 + 0.5});
    // Jitter grows with the block duration but stays far below the raw steps.
    CheckScenario("per-block wakes, 1024-sample blocks", RunScenario(1024, 1024.0 / SampleRate),
        ScenarioLimits{15.0, 2.0, halfBlock1024 + 0.5});
    TestFallbacks();
    TestStandstill();
    TestPlayedFrames();
    if (failureCount == 0)
    {
        std::cout << "Audio mixer clock estimator tests passed.\n";
    }
    return failureCount == 0 ? 0 : 1;
}

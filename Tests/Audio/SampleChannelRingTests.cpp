#include "SampleChannelRingTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <optional>
#include <string_view>
#include <vector>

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

    // What the backend would hold for one native channel.
    struct ProbeState
    {
        bool playing{true};
        bool paused{};
        float volume{1.0F};
        float pitch{1.0F};
        int stops{};
        // A live channel that refuses every call with this backend code.
        std::optional<int> refuse;
    };

    // A SampleChannel over a ProbeState the test owns; the ring only borrows it, as it borrows a backend's channels.
    class ProbeChannel
    {
    public:
        ProbeChannel() = default;
        explicit ProbeChannel(ProbeState& state) noexcept : state_(&state) {}

        [[nodiscard]] bool IsPlaying() const noexcept { return state_ != nullptr && state_->playing; }
        [[nodiscard]] bool IsPaused() const noexcept { return IsPlaying() && state_->paused; }
        [[nodiscard]] SampleChannelResult Stop() noexcept
        {
            return Call([](ProbeState& state) noexcept { ++state.stops; state.playing = false; });
        }
        [[nodiscard]] SampleChannelResult SetPaused(const bool paused) noexcept
        {
            return Call([paused](ProbeState& state) noexcept { state.paused = paused; });
        }
        [[nodiscard]] SampleChannelResult SetVolume(const float volume) noexcept
        {
            return Call([volume](ProbeState& state) noexcept { state.volume = volume; });
        }
        [[nodiscard]] SampleChannelResult SetPitch(const float pitch) noexcept
        {
            return Call([pitch](ProbeState& state) noexcept { state.pitch = pitch; });
        }

    private:
        template <typename Change>
        [[nodiscard]] SampleChannelResult Call(const Change& change) noexcept
        {
            if (!IsPlaying())
                return {};
            if (state_->refuse)
                return {.error = state_->refuse};
            change(*state_);
            return {};
        }

        // Borrowed from the test, which keeps every state alive past the ring.
        ProbeState* state_{};
    };
    static_assert(SampleChannel<ProbeChannel>);
    using Ring = SampleChannelRing<ProbeChannel>;

    // Round robin: the newest start takes the next slot; the third start stops the first, the oldest.
    void TestRoundRobin()
    {
        std::vector<ProbeState> states(5);
        Ring ring{ProbeChannel{states[0]}};
        Check(ring.SoundingCount() == 1 && ring.Newest().IsPlaying(), "A ring starts with its first channel.");
        Check(!ring.Start(ProbeChannel{states[1]}), "The second start takes the free slot.");
        Check(ring.SoundingCount() == 2 && states[0].stops == 0, "The first start's tail goes on beside the second.");
        Check(!ring.Start(ProbeChannel{states[2]}), "The third start takes the oldest slot.");
        Check(states[0].stops == 1 && states[1].stops == 0 && ring.SoundingCount() == 2,
              "The third start stops the oldest channel and keeps the second.");
        Check(!ring.Start(ProbeChannel{states[3]}) && states[1].stops == 1 && states[2].stops == 0,
              "The fourth start stops the second, the oldest left.");
        Check(ring.Newest().IsPlaying() && ring.SoundingCount() == 2, "The newest start is the one Newest gives.");
        Check(!ring.Stop() && ring.SoundingCount() == 0 && states[2].stops == 1 && states[3].stops == 1,
              "Stop reaches every slot.");
    }

    // A start into a slot whose channel already ended does not stop anything; an empty ring counts nothing.
    void TestEndedSlots()
    {
        Ring empty;
        Check(empty.SoundingCount() == 0 && !empty.IsPlaying() && !empty.Stop() && !empty.SetPaused(true),
              "An empty ring sounds nothing, and calls on it are not failures.");
        std::vector<ProbeState> states(3);
        Ring ring{ProbeChannel{states[0]}};
        states[0].playing = false;
        Check(!ring.Start(ProbeChannel{states[1]}) && !ring.Start(ProbeChannel{states[2]}),
              "Starts over an ended channel succeed.");
        Check(states[0].stops == 0 && ring.SoundingCount() == 2, "An ended channel is not stopped again.");
        states[1].playing = false;
        Check(!ring.SetVolume(.5F) && states[2].volume == .5F,
              "A call skips the channel that ended (the mixer released it) and reaches the live one.");
    }

    // Pause, volume and pitch reach both slots; a live channel's refusal comes back as its backend code.
    void TestControl()
    {
        std::vector<ProbeState> states(3);
        Ring ring{ProbeChannel{states[0]}};
        Check(!ring.Start(ProbeChannel{states[1]}), "Two starts.");
        Check(!ring.SetPaused(true) && states[0].paused && states[1].paused, "Pausing reaches both channels.");
        Check(!ring.SetPaused(false) && !states[0].paused && !states[1].paused, "Resuming reaches both channels.");
        Check(!ring.SetVolume(.25F) && states[0].volume == .25F && states[1].volume == .25F,
              "Volume reaches both channels.");
        Check(!ring.SetPitch(1.5F) && states[0].pitch == 1.5F && states[1].pitch == 1.5F,
              "Pitch reaches both channels.");
        states[0].refuse = 7;
        Check(ring.SetPitch(2.0F) == 7 && states[1].pitch == 2.0F,
              "A live channel's refusal is returned; the other channel still gets the call.");
        Check(ring.Start(ProbeChannel{states[2]}) == 7 && ring.Newest().IsPlaying() && states[2].stops == 0,
              "A start over a live channel that refuses to stop leaves the ring as it was.");
        Check(ring.SoundingCount() == 2, "The refusing channel and the newest still sound.");
        states[0].refuse.reset();
    }

    // A paused earlier channel is stopped by the next start, so resuming never replays its cut-off tail. While the
    // newest start is held paused for a seek, a pause request reaches only the earlier channels.
    void TestPausedSlots()
    {
        std::vector<ProbeState> states(3);
        Ring ring{ProbeChannel{states[0]}};
        Check(!ring.SetPaused(true) && states[0].paused, "The first channel is paused.");
        Check(!ring.Start(ProbeChannel{states[1]}) && states[0].stops == 1 && ring.SoundingCount() == 1,
              "A start stops the paused earlier channel though its slot is not the next one's turn.");
        Check(!ring.Start(ProbeChannel{states[2]}) && states[1].stops == 0 && ring.SoundingCount() == 2,
              "The next start takes the stopped channel's slot; the unpaused one goes on.");
        states[2].paused = true;
        std::vector<ProbeState> later(1);
        Check(!ring.Start(ProbeChannel{later[0]}) && states[2].stops == 1 && states[1].stops == 1,
              "A start stops the paused newest channel and the next slot's channel.");

        std::vector<ProbeState> held(2);
        Ring seeking{ProbeChannel{held[0]}};
        Check(!seeking.Start(ProbeChannel{held[1]}), "Two starts before the held seek.");
        held[1].paused = true;
        Check(!seeking.SetEarlierPaused(false) && !held[0].paused && held[1].paused,
              "SetEarlierPaused leaves the newest start as it is.");
        Check(!seeking.SetEarlierPaused(true) && held[0].paused && held[1].paused,
              "SetEarlierPaused reaches the earlier channel.");
        Ring single;
        Check(!single.SetEarlierPaused(true), "A ring without earlier channels has nothing to pause.");
    }

    // Destroying the ring stops what it still plays (RAII).
    void TestDestruction()
    {
        std::vector<ProbeState> states(2);
        {
            Ring ring{ProbeChannel{states[0]}};
            Check(!ring.Start(ProbeChannel{states[1]}), "Two starts before destruction.");
        }
        Check(states[0].stops == 1 && states[1].stops == 1, "Destroying the ring stops both channels.");
    }

    // Many starts, as Buzz ticks make them: never more than SampleChannelRingSize sounding, each old one stopped once.
    void TestManyStarts()
    {
        constexpr std::size_t Starts = 100'000;
        std::vector<ProbeState> states(Starts);
        std::size_t most = 0;
        {
            Ring ring{ProbeChannel{states[0]}};
            for (std::size_t start = 1; start < Starts; ++start)
            {
                Check(!ring.Start(ProbeChannel{states[start]}), "Every start succeeds.");
                most = std::max(most, ring.SoundingCount());
            }
        }
        bool stoppedOnce = true;
        for (const ProbeState& state : states)
            stoppedOnce = stoppedOnce && state.stops == 1 && !state.playing;
        Check(most == SampleChannelRingSize && stoppedOnce,
              "Many starts keep the ring size, and every channel is stopped exactly once by the end.");
    }
} // namespace

int TestSampleChannelRing()
{
    failureCount = 0;
    TestRoundRobin();
    TestEndedSlots();
    TestControl();
    TestPausedSlots();
    TestDestruction();
    TestManyStarts();
    if (failureCount != 0)
        return 1;
    std::cout << "All sample channel ring tests passed.\n";
    return 0;
}

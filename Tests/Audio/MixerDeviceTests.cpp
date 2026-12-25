#include "MixerDeviceTests.h"

#include "TemporaryWave.h"

#include "PhantomCore.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr int Rate = 48000;
    constexpr std::uint32_t Block = 256;
    // How far the moment a frame is heard may move across changes of the stream: a millisecond. The steered
    // devices tell their latency exactly, so what is left is rounding and the half millisecond a settled stream is
    // left off the line (AudioStreamHandover::SettleToleranceDivisor).
    constexpr std::int64_t HeardTolerance = Rate / 1000;
    // What a device may be off while it only guesses its latency: 2.5 ms, as measured on WASAPI's first blocks.
    constexpr std::int32_t GuessError = 120;
    // A steered device tells its latency by a guess for this part of a second: a tenth, as a stream is checked by
    // what its blocks say from an eighth of a second on.
    constexpr std::uint64_t GuessDivisor = 10;
    // A stream that told its latency wrongly is set right after this part of a second.
    constexpr std::uint64_t CheckDivisor = 4;
    // The estimator answers by itself once it knows this many wakes of the output's thread since its history began
    // (AudioMixerClock.cpp: 8 wakes with a neighbour on both sides).
    constexpr std::uint64_t FewestWakesToAnswer = 8;
    // What every steered device takes beyond its buffer: 10 ms, so a latency can be told too short from the first
    // block on (the pacing output's buffer starts empty).
    constexpr std::uint32_t DeviceFrames = Rate / 100;

    // A sound whose samples say where it is: frame f is (f % 16384) + 1 on the left and (f / 16384) + 1 on the right,
    // in 16-bit steps, so silence and a sample in a ramp are told apart from a place.
    constexpr std::uint32_t CounterWrap = 16384;
    constexpr float SixteenBitSteps = 32768.0F;

    [[nodiscard]] std::vector<std::int16_t> Counter(const std::uint32_t frames)
    {
        std::vector<std::int16_t> samples(static_cast<std::size_t>(frames) * 2);
        for (std::uint32_t frame = 0; frame < frames; ++frame)
        {
            samples[static_cast<std::size_t>(frame) * 2] = static_cast<std::int16_t>(frame % CounterWrap + 1);
            samples[static_cast<std::size_t>(frame) * 2 + 1] = static_cast<std::int16_t>(frame / CounterWrap + 1);
        }
        return samples;
    }

    [[nodiscard]] std::optional<std::int64_t> PlaceOf(const float left, const float right) noexcept
    {
        const float low = left * SixteenBitSteps;
        const float high = right * SixteenBitSteps;
        const bool whole = std::abs(low - std::round(low)) < 0.001F && std::abs(high - std::round(high)) < 0.001F;
        if (!whole || low < 0.5F || high < 0.5F)
            return std::nullopt;
        return (std::llround(high) - 1) * CounterWrap + (std::llround(low) - 1);
    }

    [[nodiscard]] std::int64_t TicksPerSecond()
    {
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        return frequency.QuadPart;
    }

    // System time in frames.
    [[nodiscard]] std::int64_t FramesAt(const std::int64_t ticks, const std::int64_t ticksPerSecond)
    {
        return ticks / ticksPerSecond * Rate + ticks % ticksPerSecond * Rate / ticksPerSecond;
    }

    void Require(const bool condition, const std::string& message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    void Expect(const std::optional<std::string>& failed, const char* const what)
    {
        if (failed)
            throw std::runtime_error(std::string(what) + ": " + *failed);
    }

    // The devices of a PC as the test arranges them, and what the outputs did with them. Client thread only.
    struct DeviceWorld
    {
        // The system's default device first.
        std::vector<AudioDeviceInfo> devices;
        // Told by the next Update of an output, once.
        bool changed{};
        std::optional<std::string> lost;
        // The next opens fail, whatever the device.
        int opensToFail{};
        // A device of this name never opens.
        std::string broken;
        // A device of this name plays this many frames later than the others (a slow one, as over Bluetooth).
        std::string slow;
        std::uint32_t slowFrames{};
        // Every stream tells its latency this much too short (too long when negative) for its first tenth of a
        // second. Read by the output's thread.
        std::atomic<std::int32_t> guessError{};
        // Every device takes this many frames longer from now on, and says so: the engine behind it changed its
        // period while the stream plays. Read by the output's thread.
        std::atomic<std::int32_t> shiftFrames{};
        // Where the counter sound's frame 0 is heard, in frames of system time, block by block: written by the
        // output's thread, read once it stopped or by count.
        std::vector<std::int64_t> heard = std::vector<std::int64_t>(400000);
        std::atomic<std::size_t> heardCount{};
        std::int64_t ticksPerSecond = TicksPerSecond();
        // How often the output's thread woke, counted before the wake is mixed, and how many frames the stream that
        // plays was given before the block being mixed. Written by the output's thread.
        std::atomic<std::uint64_t> wakes{};
        std::atomic<std::uint64_t> streamed{};
        // As with WASAPI exclusive: a device that is open cannot be opened a second time.
        bool heldAlone{};
        std::vector<std::string> held;

        // Every open that was asked for, and the ones that opened.
        std::vector<AudioOutputRequest> requests;
        std::vector<std::string> opened;
        int closes{};

        void Set(std::vector<std::string> names, const int sampleRate = Rate)
        {
            devices.clear();
            for (std::string& name : names)
                devices.push_back(AudioDeviceInfo{.backend = AudioOutputBackend::Wasapi,
                                                  .driverIndex = static_cast<int>(devices.size()),
                                                  .name = std::move(name),
                                                  .sampleRate = sampleRate,
                                                  .speakerChannels = 2});
            changed = true;
        }
    };

    // An output with devices that plays to nothing: a NoSound output paces it. It stands for WASAPI.
    class SteeredOutput final : public IAudioOutput, private IAudioOutputSource
    {
    public:
        explicit SteeredOutput(DeviceWorld& world) : world_(world) {}
        ~SteeredOutput() override { Close(); }

        [[nodiscard]] AudioOutputBackend Kind() const noexcept override { return AudioOutputBackend::Wasapi; }
        [[nodiscard]] std::variant<std::vector<AudioDeviceInfo>, std::string> Devices() override { return world_.devices; }

        [[nodiscard]] std::variant<AudioOutputStream, std::string> Open(const AudioOutputRequest& request) override
        {
            Close();
            world_.requests.push_back(request);
            const int index = request.deviceIndex.value_or(0);
            if (index < 0 || static_cast<std::size_t>(index) >= world_.devices.size())
                return std::string("There is no device to open.");
            const AudioDeviceInfo& device = world_.devices[static_cast<std::size_t>(index)];
            if (world_.opensToFail > 0)
            {
                --world_.opensToFail;
                return std::string("The device is not ready.");
            }
            if (device.name == world_.broken)
                return std::string("The device is broken.");
            if (world_.heldAlone && std::ranges::find(world_.held, device.name) != world_.held.end())
                return std::string("The device is in use.");

            auto paced = pace_->Open(AudioOutputRequest{.deviceIndex = std::nullopt,
                                                        .sampleRate = request.sampleRate.value_or(device.sampleRate),
                                                        .blockFrames = request.blockFrames});
            if (std::string* const reason = std::get_if<std::string>(&paced))
                return std::move(*reason);
            AudioOutputStream stream = std::get<AudioOutputStream>(paced);
            stream.deviceIndex = index;
            name_ = device.name;
            delayFrames_ = DeviceFrames + (name_ == world_.slow ? world_.slowFrames : 0);
            guessFrames_ = static_cast<std::uint64_t>(stream.sampleRate) / GuessDivisor;
            world_.held.push_back(name_);
            world_.opened.push_back(name_);
            return stream;
        }

        [[nodiscard]] std::optional<std::string> Start(IAudioOutputSource& source) override
        {
            source_ = &source;
            streamFrames_ = 0;
            world_.streamed.store(0, std::memory_order_release);
            return pace_->Start(*this);
        }

        [[nodiscard]] AudioOutputChanges Update() override
        {
            static_cast<void>(pace_->Update());
            AudioOutputChanges changes{.devicesChanged = std::exchange(world_.changed, false)};
            if (!name_.empty())
                changes.lost = std::exchange(world_.lost, std::nullopt);
            return changes;
        }

        void Stop() noexcept override { pace_->Stop(); }

        void Close() noexcept override
        {
            pace_->Close();
            if (name_.empty())
                return;
            std::erase(world_.held, name_);
            name_.clear();
            ++world_.closes;
        }

    private:
        // The pacing output's thread. The backend is told the device's latency (a guess at first), and the block it
        // mixed says where the counter sound is heard by the latency the device really has.
        void Render(const AudioOutputBlock& block) noexcept override
        {
            const std::uint32_t latency = static_cast<std::uint32_t>(
                static_cast<std::int64_t>(block.latencyFrames) + delayFrames_ + world_.shiftFrames.load(std::memory_order_relaxed));
            AudioOutputBlock told = block;
            const std::int64_t guessed = static_cast<std::int64_t>(latency) - world_.guessError.load(std::memory_order_relaxed);
            told.latencyFrames = streamFrames_ < guessFrames_ ? static_cast<std::uint32_t>(std::max<std::int64_t>(guessed, 0)) : latency;
            if (block.performanceCounterTicks != wakeTicks_)
                world_.wakes.fetch_add(1, std::memory_order_release);
            wakeTicks_ = block.performanceCounterTicks;
            world_.streamed.store(streamFrames_, std::memory_order_release);
            streamFrames_ += block.frames;
            source_->Render(told);
            const std::size_t count = world_.heardCount.load(std::memory_order_relaxed);
            for (std::uint32_t frame = 0; frame < block.frames && count < world_.heard.size(); ++frame)
            {
                const std::optional<std::int64_t> place = PlaceOf(block.samples[frame * 2], block.samples[frame * 2 + 1]);
                if (!place)
                    continue;
                world_.heard[count] = FramesAt(block.performanceCounterTicks, world_.ticksPerSecond) + latency + frame - *place;
                world_.heardCount.store(count + 1, std::memory_order_release);
                break;
            }
        }

        // The test's; it outlives the backend and its outputs.
        DeviceWorld& world_;
        std::unique_ptr<IAudioOutput> pace_ = CreateNoSoundAudioOutput();
        IAudioOutputSource* source_{}; // style-allow(raw-pointer-member): borrowed from Start until the pacing output stops
        // The device that is open; empty while closed.
        std::string name_;
        std::uint32_t delayFrames_{};
        // Frames of the stream for which the latency is a guess, and frames it was asked for so far.
        std::uint64_t guessFrames_{};
        // The time of the block before: blocks of one wake carry the same.
        std::int64_t wakeTicks_{};
        std::uint64_t streamFrames_{};
    };

    // A backend on steered devices with one long sound playing, so there is a timeline to keep.
    struct Stage
    {
        explicit Stage(std::vector<std::string> names, const bool play = true)
        {
            world.Set(std::move(names));
            world.changed = false;
            backend = CreateMixerAudioBackendWith([this](const AudioOutputBackend kind) -> std::unique_ptr<IAudioOutput> {
                if (kind == AudioOutputBackend::Wasapi)
                    return std::make_unique<SteeredOutput>(world);
                return CreateEngineAudioOutput(kind);
            });
            AudioConfig config;
            config.dspBufferLength = Block;
            config.maxVirtualChannels = 8;
            Expect(backend->Initialize(config), "initialize");
            if (!play)
                return;
            auto loaded = CreateMixerAudioClipBackend(*backend, wave.path, AudioLoadMode::Sample);
            Require(std::holds_alternative<std::unique_ptr<IAudioClipBackend>>(loaded), "The sound must load.");
            clip = std::move(std::get<std::unique_ptr<IAudioClipBackend>>(loaded));
            static_cast<void>(clip->Poll());
            auto played = clip->Play(AudioPlaybackSettings{}, nullptr);
            Require(std::holds_alternative<std::unique_ptr<IAudioVoiceBackend>>(played), "The sound must play.");
            voice = std::move(std::get<std::unique_ptr<IAudioVoiceBackend>>(played));
            Run(200);
            heardAtFirst = Heard(0);
        }
        Stage(const Stage&) = delete;
        Stage& operator=(const Stage&) = delete;

        // Updates for a while, as a Client's frames would.
        void Run(const int milliseconds)
        {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
            while (std::chrono::steady_clock::now() < until)
            {
                backend->Update();
                for (std::string& line : backend->TakeRecords())
                    records.push_back(std::move(line));
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }

        [[nodiscard]] std::string Playing() const
        {
            const std::optional<int> index = backend->ActiveDriverIndex();
            const std::vector<AudioDeviceInfo>& devices = backend->OutputDrivers();
            if (!index || static_cast<std::size_t>(*index) >= devices.size())
                return {};
            return devices[static_cast<std::size_t>(*index)].name;
        }

        [[nodiscard]] bool Recorded(const std::string_view text) const
        {
            return std::ranges::any_of(records, [text](const std::string& line) { return line.find(text) != std::string::npos; });
        }

        // The sound goes on and the clock moved on from `before`.
        void RequireTimeline(const std::uint64_t before, const char* const when) const
        {
            Require(voice->IsPlaying(), std::string("The sound must go on ") + when + ".");
            Require(backend->DspClock() > before, std::string("The clock must go on ") + when + ".");
        }

        // Where the sound's frame 0 is heard, as the blocks from `from` on say it: the middle one of them.
        [[nodiscard]] std::int64_t Heard(const std::size_t from) const
        {
            const std::size_t count = world.heardCount.load(std::memory_order_acquire);
            Require(count > from, "The sound must be heard.");
            std::vector<std::int64_t> values(world.heard.begin() + static_cast<std::ptrdiff_t>(from),
                                             world.heard.begin() + static_cast<std::ptrdiff_t>(count));
            std::ranges::nth_element(values, values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2));
            return values[values.size() / 2];
        }

        // Plays on for a while and requires that the sound is heard when it was at the start, however the stream
        // changed in between.
        void RequireHeardAsBefore(const char* const when, const std::int64_t tolerance = HeardTolerance)
        {
            // Past the wait of a stream that was early and the quarter of a second after which a stream is checked.
            Run(550);
            const std::size_t from = world.heardCount.load(std::memory_order_acquire);
            Run(150);
            const std::int64_t moved = Heard(from) - heardAtFirst;
            Require(std::abs(moved) <= tolerance, std::string("The sound must be heard when it was before ") + when + ": it moved by " +
                                                      std::to_string(moved) + " frames.");
        }

        // After a change of device, with streams that tell their latency too long at first: runs to the wait in the
        // middle of the new stream and on until the estimated clock answers by itself again. Says how often the
        // output's thread woke between the Update that recorded the wait and that answer. Empty when this thread was
        // held for so long that the wait's record cannot be told from the one of the stream's start.
        [[nodiscard]] std::optional<std::uint64_t> WakesUntilTheEstimatorAnswersAfterTheWait()
        {
            // A wait at the stream's start is over, and recorded here, well before the stream is set right.
            const std::uint64_t checked = static_cast<std::uint64_t>(Rate) / CheckDivisor;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (world.streamed.load(std::memory_order_acquire) + checked / 4 < checked)
            {
                Require(std::chrono::steady_clock::now() < deadline, "The new stream must play.");
                Run(1);
            }
            Run(1);
            if (world.streamed.load(std::memory_order_acquire) >= checked)
                return std::nullopt;
            return WakesUntilTheEstimatorAnswersAfter("frames early");
        }

        // Runs until the engine records `text` anew, a wait of the clock, and on until the estimated clock answers by
        // itself again. Says how often the output's thread woke between the Update that recorded it and that answer:
        // an estimator that began a new history needs wakes to answer, one that kept its history answers at once.
        [[nodiscard]] std::uint64_t WakesUntilTheEstimatorAnswersAfter(const std::string_view text)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            std::optional<std::uint64_t> wakesAtTheRecord;
            while (!wakesAtTheRecord)
            {
                Require(std::chrono::steady_clock::now() < deadline, "The engine must record a wait: " + std::string(text));
                const std::uint64_t wakes = world.wakes.load(std::memory_order_acquire);
                const std::size_t known = records.size();
                Run(1);
                const bool waited = std::ranges::any_of(records.begin() + static_cast<std::ptrdiff_t>(known), records.end(),
                                                        [text](const std::string& line) { return line.find(text) != std::string::npos; });
                if (waited)
                    wakesAtTheRecord = wakes;
            }
            // An estimator that does not answer for seconds has not answered by what it knew before the wait either.
            while (std::chrono::steady_clock::now() < deadline)
            {
                backend->Update();
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                const bool answers = backend->EstimateDspClock(now.QuadPart).smoothed;
                const std::uint64_t wakes = world.wakes.load(std::memory_order_acquire);
                if (answers)
                    return wakes - *wakesAtTheRecord;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return std::numeric_limits<std::uint64_t>::max();
        }

        // 20 seconds of the counter sound.
        TemporaryWave wave{"mixer-device", 2, Rate, Counter(Rate * 20)};
        std::int64_t heardAtFirst{};
        DeviceWorld world;
        std::unique_ptr<IAudioBackend> backend;
        std::unique_ptr<IAudioClipBackend> clip;
        std::unique_ptr<IAudioVoiceBackend> voice;
        std::vector<std::string> records;
    };

    void AutomaticPlaysOnTheDefaultDevice()
    {
        Stage stage({"Speakers", "Headphones"});
        Require(stage.backend->ActiveOutput() == AudioOutputBackend::Wasapi, "Automatic must open the device output.");
        Require(stage.backend->RequestedOutput() == AudioOutputBackend::Automatic, "The request stays Automatic.");
        Require(stage.backend->DriverCount() == 2 && stage.Playing() == "Speakers", "The default device must play, not " + stage.Playing() + ".");
        Require(stage.Recorded("playing on Speakers at 48000 Hz"), "The engine record must say what plays.");
        Require(!stage.world.requests.front().deviceIndex.has_value(), "The default device is asked for without an index.");
        // Asking for the output that Automatic stands for opens nothing.
        Expect(stage.backend->SetOutputBackend(AudioOutputBackend::Wasapi), "ask for WASAPI by name");
        Require(stage.world.requests.size() == 1 && stage.backend->RequestedOutput() == AudioOutputBackend::Wasapi,
                "The output that plays must only be noted as the request.");
    }

    void TheDefaultDeviceIsFollowed()
    {
        Stage stage({"Speakers", "Headphones"});
        const std::uint64_t before = stage.backend->DspClock();
        stage.world.Set({"Headphones", "Speakers"});
        stage.Run(50);
        Require(stage.Playing() == "Headphones", "The new default device must play, not " + stage.Playing() + ".");
        Require(stage.world.closes == 1, "The old device must be closed once.");
        stage.RequireTimeline(before, "when the default device changes");
        stage.RequireHeardAsBefore("the default device changed");

        // A device that only joins the list changes nothing.
        const std::size_t opens = stage.world.opened.size();
        stage.world.Set({"Headphones", "Speakers", "Monitor"});
        stage.Run(50);
        Require(stage.world.opened.size() == opens && stage.backend->DriverCount() == 3, "A new device must only join the list.");
        Require(stage.Recorded("still playing on Headphones"), "The engine record must say that the device plays on.");
    }

    void AChosenDeviceStays()
    {
        Stage stage({"Speakers", "Headphones", "Monitor"});
        Expect(stage.backend->SetOutputDriver(1), "choose Headphones");
        Require(stage.Playing() == "Headphones", "The chosen device must play.");
        const std::uint64_t before = stage.backend->DspClock();

        // Another default and another order: the chosen device plays on, at its new place in the list.
        const std::size_t opens = stage.world.opened.size();
        stage.world.Set({"Monitor", "Speakers", "Headphones"});
        stage.Run(50);
        Require(stage.world.opened.size() == opens, "A chosen device must not be opened again when the default changes.");
        Require(stage.backend->ActiveDriverIndex() == 2 && stage.Playing() == "Headphones", "The chosen device must be found at its new place.");

        // It is removed: the default takes over and the choice is forgotten, so the default is followed from here.
        stage.world.Set({"Monitor", "Speakers"});
        stage.world.lost = "The device was removed.";
        stage.Run(50);
        Require(stage.Playing() == "Monitor", "The default device must take over, not " + stage.Playing() + ".");
        Require(stage.Recorded("the chosen output device Headphones is gone"), "The engine record must say that the choice is gone.");
        stage.world.Set({"Speakers", "Monitor"});
        stage.Run(50);
        Require(stage.Playing() == "Speakers", "With the choice gone the default device must be followed.");
        stage.RequireTimeline(before, "through all of it");
        stage.RequireHeardAsBefore("the chosen device went and the default changed");

        // Choosing the device that plays opens nothing, and pins it.
        const std::size_t pinned = stage.world.opened.size();
        Expect(stage.backend->SetOutputDriver(0), "choose the device that plays");
        stage.world.Set({"Monitor", "Speakers"});
        stage.Run(50);
        Require(stage.world.opened.size() == pinned && stage.Playing() == "Speakers", "The device that plays must be pinned by choosing it.");
        Require(stage.backend->SetOutputDriver(5).has_value(), "An index outside the list must be refused.");
    }

    void NoSoundStandsInAndGivesWay()
    {
        Stage stage({"Speakers"});
        const std::uint64_t before = stage.backend->DspClock();
        stage.world.Set({});
        stage.world.lost = "The device was removed.";
        stage.Run(100);
        Require(stage.backend->ActiveOutput() == AudioOutputBackend::NoSound, "NoSound must stand in when no device is left.");
        Require(stage.backend->RequestedOutput() == AudioOutputBackend::Automatic, "The request stays as the Client made it.");
        Require(stage.backend->DriverCount() == 0 && !stage.backend->ActiveDriverIndex(), "No device is listed or in use.");
        Require(stage.Recorded("was lost") && stage.Recorded("mixed unheard"), "The engine record must say what happened.");
        stage.RequireTimeline(before, "while NoSound stands in");
        const std::uint64_t unheard = stage.backend->DspClock();

        stage.world.Set({"Headphones"});
        stage.Run(100);
        Require(stage.backend->ActiveOutput() == AudioOutputBackend::Wasapi && stage.Playing() == "Headphones",
                "The device output must play again when a device comes.");
        stage.RequireTimeline(unheard, "when the device output plays again");
        stage.RequireHeardAsBefore("NoSound stood in");
    }

    // A device that is there but not ready yet: no change of the list follows, so the tries shortly after find it.
    void AStandInIsTriedAgainShortlyAfter()
    {
        Stage stage({"Speakers"});
        const std::size_t asked = stage.world.requests.size();
        stage.world.opensToFail = 2;
        stage.world.lost = "The device stopped.";
        stage.Run(100);
        Require(stage.backend->ActiveOutput() == AudioOutputBackend::NoSound, "NoSound must stand in while the device does not open.");
        Require(stage.backend->DriverCount() == 1, "The device stays in the list while NoSound stands in.");
        stage.Run(1000);
        Require(stage.backend->ActiveOutput() == AudioOutputBackend::NoSound, "The first try after 500 ms fails as arranged.");
        stage.Run(1200);
        Require(stage.backend->ActiveOutput() == AudioOutputBackend::Wasapi, "The second try must bring the device back.");
        Require(stage.world.requests.size() == asked + 3, "Three opens: when it was lost and the two tries, not " +
                                                              std::to_string(stage.world.requests.size() - asked) + ".");
        Require(stage.voice->IsPlaying(), "The sound must go on.");
    }

    void AFailedChangeGoesBack()
    {
        Stage stage({"Speakers", "Broken", "Headphones"});
        stage.world.broken = "Broken";
        const std::uint64_t before = stage.backend->DspClock();
        Require(stage.backend->SetOutputDriver(1).has_value(), "A device that does not open must be refused.");
        Require(stage.backend->ActiveOutput() == AudioOutputBackend::Wasapi && stage.Playing() == "Speakers", "The device that played must play on.");
        stage.Run(50);
        stage.RequireTimeline(before, "after a refused device");
        stage.RequireHeardAsBefore("a device was refused and the old one opened again");
        // The choice was not taken: the default is still followed.
        stage.world.Set({"Headphones", "Speakers", "Broken"});
        stage.Run(50);
        Require(stage.Playing() == "Headphones", "A refused choice must not pin anything.");

        // The setting that fails leaves the old one.
        stage.world.opensToFail = 1;
        Require(stage.backend->SetDspBufferSize(Block * 2, 4).has_value(), "A buffer that does not open must be refused.");
        Require(stage.backend->DspBufferLength() == Block && stage.Playing() == "Headphones", "The buffer that played must play on.");
    }

    // An output that holds its device alone can only be opened again after it let go. Every change on the output
    // in use must work that way.
    void ADeviceHeldAloneCanBeOpenedAgain()
    {
        Stage stage({"Speakers", "Headphones"});
        stage.world.heldAlone = true;
        const std::uint64_t before = stage.backend->DspClock();
        Expect(stage.backend->SetDspBufferSize(Block * 2, 4), "another block length on a device held alone");
        Require(stage.backend->DspBufferLength() == Block * 2, "The new block length must play.");
        Expect(stage.backend->SetOutputDriver(1), "another device");
        Expect(stage.backend->SetOutputDriver(0), "and back");
        stage.world.lost = "Another program took the device.";
        stage.Run(50);
        Require(stage.Playing() == "Speakers" && stage.world.held.size() == 1, "The lost device must be opened again, once.");
        Expect(stage.backend->SetOutputBackend(AudioOutputBackend::NoSound), "to NoSound");
        Require(stage.world.held.empty(), "NoSound must leave no device open.");
        Expect(stage.backend->SetOutputBackend(AudioOutputBackend::Wasapi), "back to the device");
        stage.RequireTimeline(before, "through every change");
        stage.RequireHeardAsBefore("the buffer, the device and the output changed");
    }

    void ThePlayingRateIsKept()
    {
        Stage stage({"Speakers"});
        const std::uint64_t before = stage.backend->DspClock();
        // The new default device runs at 44100 Hz. The voice lives, so the stream is asked for the mixer's rate.
        stage.world.Set({"Interface"}, 44100);
        stage.world.lost = "The device was removed.";
        stage.Run(50);
        Require(stage.world.requests.back().sampleRate == Rate, "A playing timeline must ask for its own rate.");
        Require(stage.backend->SampleRate() == Rate && stage.Playing() == "Interface", "The rate must stay.");
        Require(stage.Recorded("the device runs at 44100 Hz"), "The engine record must say that the output converts.");
        stage.RequireTimeline(before, "at another device's rate");
        stage.RequireHeardAsBefore("a device of another rate took over");

        // With no voice the device's own rate is taken.
        stage.voice.reset();
        stage.Run(50);
        Expect(stage.backend->SetDspBufferSize(Block * 2, 4), "open again without a voice");
        Require(!stage.world.requests.back().sampleRate.has_value() && stage.backend->SampleRate() == 44100,
                "Without a voice the device's own rate must be taken.");
    }

    void AKindWithoutAnOutputIsRefused()
    {
        const std::unique_ptr<IAudioBackend> backend = CreateMixerAudioBackend();
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::Asio;
        const std::optional<std::string> failed = backend->Initialize(config);
        Require(failed && failed->find("ASIO") != std::string::npos, "ASIO must be refused by name until there is such an output.");

        // AudioSystem goes on to NoSound when it may not try WASAPI.
        AudioSystem audio;
        config.fallBackToWasapi = false;
        Expect(audio.Initialize(config, CreateMixerAudioBackend, CreateMixerAudioClipBackend), "fall back");
        Require(audio.ActiveOutput() == AudioOutputBackend::NoSound, "The fallback must end at NoSound.");
        Require(audio.SetOutputDriver(0).has_value(), "NoSound has no devices to choose from.");
    }

    // Devices that change with every frame, lost devices, chosen devices and buffers, all at once.
    void ChangesInQuickSuccession()
    {
        Stage stage({"Speakers", "Headphones", "Monitor"});
        const std::uint64_t clockBefore = stage.backend->DspClock();
        const auto timeBefore = std::chrono::steady_clock::now();
        constexpr int Rounds = 240;
        for (int round = 0; round < Rounds; ++round)
        {
            if (round % 3 == 0)
                stage.world.Set(round % 2 == 0 ? std::vector<std::string>{"Headphones", "Speakers", "Monitor"}
                                               : std::vector<std::string>{"Speakers", "Monitor"});
            if (round % 7 == 0)
                stage.world.lost = "The device was removed.";
            if (round % 11 == 0)
                static_cast<void>(stage.backend->SetOutputDriver(round % 3));
            if (round % 13 == 0)
                static_cast<void>(stage.backend->SetDspBufferSize(round % 2 == 0 ? Block : Block * 2, 4));
            if (round % 40 == 39)
                stage.world.Set({});
            stage.backend->Update();
            static_cast<void>(stage.backend->TakeRecords());
        }
        stage.world.Set({"Speakers"});
        stage.Run(100);
        Require(stage.backend->ActiveOutput() == AudioOutputBackend::Wasapi && stage.Playing() == "Speakers", "A device must play at the end.");
        Require(stage.world.held.size() == 1, "One device must be open at the end, not " + std::to_string(stage.world.held.size()) + ".");
        Require(stage.voice->IsPlaying(), "The sound must have lived through " + std::to_string(Rounds) + " rounds of changes.");
        // Most streams were closed before they played what they had mixed. The clock waited for each of them, so
        // the sound is where it was, not ahead by a buffer for every change.
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - timeBefore).count();
        const double moved = static_cast<double>(stage.backend->DspClock() - clockBefore) / Rate;
        std::cout << "Device changes: " << stage.world.requests.size() << " opens in " << Rounds << " rounds, " << seconds
                  << " s, the clock moved " << moved << " s.\n";
        stage.RequireHeardAsBefore(("the device changed " + std::to_string(stage.world.requests.size()) + " times").c_str());
    }

    // A device that takes 200 ms longer, as over Bluetooth. Going there the timeline skips what the device adds;
    // coming back the fast device would play what the slow one had not reached yet, so it waits in silence.
    void ASlowerDeviceIsHeardAtTheSameTime()
    {
        Stage stage({"Speakers", "Bluetooth"});
        constexpr std::uint32_t Slower = Rate / 5;
        stage.world.slow = "Bluetooth";
        stage.world.slowFrames = Slower;
        Expect(stage.backend->SetOutputDriver(1), "to the slow device");
        stage.RequireHeardAsBefore("the slow device took over");
        Require(stage.Recorded("frames passed while the output changed"), "The engine record must say that the timeline skipped.");
        Require(!stage.Recorded("frames early"), "A slower device has nothing to wait for.");

        Expect(stage.backend->SetOutputDriver(0), "back to the fast device");
        // The opening takes no time here, so the 200 ms and the slow device's buffer are waited: the clock stands
        // still meanwhile. It is read once the slow device's stream has stopped.
        const std::uint64_t clockBefore = stage.backend->DspClock();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const std::uint64_t moved = stage.backend->DspClock() - clockBefore;
        Require(moved == 0, "The clock must stand still while the fast device waits, not move by " + std::to_string(moved) + " frames.");
        stage.RequireHeardAsBefore("the fast device took over again");
        Require(stage.Recorded("frames early; it played silence while the timeline waited"), "The engine record must say that the output waited.");

        // Back and forth without a pause in between.
        for (int change = 0; change < 20; ++change)
            Expect(stage.backend->SetOutputDriver(change % 2 == 0 ? 1 : 0), "between the slow and the fast device");
        stage.RequireHeardAsBefore("20 changes between a slow and a fast device");
    }

    // Devices that tell their latency 2.5 ms too short at first, as WASAPI may. A stream is set on the line once more
    // when it has played for a quarter of a second, so neither slow changes (each stream settled) nor quick ones
    // (none settled) move the sound, however many there are.
    void GuessedLatenciesDoNotAddUp()
    {
        Stage stage({"Speakers", "Headphones"});
        stage.Run(300);
        stage.world.guessError.store(GuessError, std::memory_order_relaxed);
        constexpr int SlowChanges = 12;
        for (int change = 0; change < SlowChanges; ++change)
        {
            Expect(stage.backend->SetOutputDriver(change % 2 == 0 ? 1 : 0), "another device");
            stage.Run(500);
            if (change % 4 == 3)
                stage.RequireHeardAsBefore((std::to_string(change + 1) + " devices that guessed their latency").c_str());
        }
        Require(stage.Recorded("frames passed while the output changed"), "The guess must be made up for once the stream tells its latency.");

        constexpr int QuickChanges = 30;
        for (int change = 0; change < QuickChanges; ++change)
        {
            Expect(stage.backend->SetDspBufferSize(change % 2 == 0 ? Block * 2 : Block, 4), "another block length");
            stage.Run(change % 3 * 20);
        }
        stage.RequireHeardAsBefore("30 quick changes of the buffer");
        const std::int64_t moved = stage.Heard(stage.world.heardCount.load(std::memory_order_acquire) - 10) - stage.heardAtFirst;
        std::cout << "Guessed latencies: after " << SlowChanges << " slow and " << QuickChanges << " quick changes the sound is heard "
                  << moved << " frames from where it was.\n";
    }

    // A stream that turns out to be early once it tells its latency waits in the middle of playing. The estimated
    // clock must begin a new history then: what it remembers of the blocks before the wait would keep it ahead by the
    // wait. Whether it did is told by counting, not by reading the estimate against the system clock: where the
    // estimate is depends on how regularly the output's thread wakes, which a busy PC changes by more than the wait.
    void TheEstimatedClockWaitsToo()
    {
        Stage stage({"Speakers", "Headphones"});
        stage.Run(400);
        // 10 ms too long: little enough that an estimator which kept its history would still trust it.
        stage.world.guessError.store(-Rate / 100, std::memory_order_relaxed);
        constexpr int Attempts = 8;
        std::optional<std::uint64_t> wakes;
        for (int attempt = 0; attempt < Attempts && !wakes; ++attempt)
        {
            Expect(stage.backend->SetOutputDriver(attempt % 2 == 0 ? 1 : 0), "another device");
            wakes = stage.WakesUntilTheEstimatorAnswersAfterTheWait();
        }
        Require(wakes.has_value(), "The PC was too busy to tell the wait in the middle of a stream from the one at its start, " +
                                       std::to_string(Attempts) + " times.");
        std::cout << "Estimated clock: after a wait in the middle of a stream it answered by itself again "
                  << (*wakes == std::numeric_limits<std::uint64_t>::max() ? std::string("never") : std::to_string(*wakes) + " wakes later") << ".\n";
        Require(*wakes >= FewestWakesToAnswer, "The estimated clock must begin a new history when the clock waited, not answer " + std::to_string(*wakes) +
                                           " wakes later by what it knew before.");
        stage.RequireHeardAsBefore("a stream waited in the middle of playing");
    }

    // The device begins to take longer, then shorter, while its stream plays. A quarter of a second later the
    // timeline has skipped or waited, and the sound is heard when it was.
    void AShiftWhilePlayingIsMadeUpFor()
    {
        Stage stage({"Speakers"});
        stage.Run(400);
        const std::size_t opens = stage.world.opened.size();
        constexpr std::int32_t Later = Rate / 80;
        stage.world.shiftFrames.store(Later, std::memory_order_relaxed);
        stage.Run(100);
        const std::int64_t unanswered = stage.Heard(stage.world.heardCount.load(std::memory_order_acquire) - 3) - stage.heardAtFirst;
        Require(std::abs(unanswered - Later) <= HeardTolerance, "Until the check the sound is heard as late as the device made it, not " +
                                                                    std::to_string(unanswered) + " frames.");
        stage.RequireHeardAsBefore("the device began to play later");
        Require(stage.Recorded("frames later; the timeline skipped them (1 shifts on this stream)"),
                "The engine record must say what was skipped and how often.");

        // The clock waits for the 480 frames the device plays earlier, and the estimated clock begins a new history.
        stage.Run(400);
        stage.world.shiftFrames.store(Later - Rate / 100, std::memory_order_relaxed);
        const std::uint64_t wakes = stage.WakesUntilTheEstimatorAnswersAfter("frames earlier; it played silence while the timeline waited (2 shifts on this stream)");
        Require(wakes >= FewestWakesToAnswer, "The estimated clock must begin a new history when the clock waited for a shift, not answer " +
                                                  std::to_string(wakes) + " wakes later by what it knew before.");
        stage.RequireHeardAsBefore("the device began to play earlier");
        Require(stage.world.opened.size() == opens && stage.voice->IsPlaying(), "A shift opens nothing and the sound goes on.");
    }

    // What another program's stream asks of its source: silence.
    class SilentSource final : public IAudioOutputSource
    {
    public:
        void Render(const AudioOutputBlock& block) noexcept override { std::ranges::fill(block.samples, 0.0F); }
    };

    // The real WASAPI output, with every block noted: where the block says the timeline is heard, in frames of system
    // time less the clock. Taken at the block's end, where the clock was read.
    struct Listened
    {
        IAudioBackend* backend{};
        std::vector<std::int64_t> lines = std::vector<std::int64_t>(100000);
        std::atomic<std::size_t> count{};
        std::int64_t ticksPerSecond = TicksPerSecond();

        // The middle one of what the blocks from `from` on said, in frames of system time at `rate`.
        [[nodiscard]] std::int64_t Line(const std::size_t from) const
        {
            const std::size_t noted = count.load(std::memory_order_acquire);
            Require(noted > from, "The device must have asked for blocks.");
            std::vector<std::int64_t> values(lines.begin() + static_cast<std::ptrdiff_t>(from), lines.begin() + static_cast<std::ptrdiff_t>(noted));
            std::ranges::nth_element(values, values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2));
            return values[values.size() / 2];
        }
    };

    class ListeningOutput final : public IAudioOutput, private IAudioOutputSource
    {
    public:
        explicit ListeningOutput(Listened& listened) : listened_(listened) {}

        [[nodiscard]] AudioOutputBackend Kind() const noexcept override { return device_->Kind(); }
        [[nodiscard]] std::variant<std::vector<AudioDeviceInfo>, std::string> Devices() override { return device_->Devices(); }
        [[nodiscard]] std::variant<AudioOutputStream, std::string> Open(const AudioOutputRequest& request) override
        {
            auto opened = device_->Open(request);
            if (const AudioOutputStream* const stream = std::get_if<AudioOutputStream>(&opened))
                rate_ = stream->sampleRate;
            return opened;
        }
        [[nodiscard]] std::optional<std::string> Start(IAudioOutputSource& source) override
        {
            source_ = &source;
            return device_->Start(*this);
        }
        void Stop() noexcept override { device_->Stop(); }
        void Close() noexcept override { device_->Close(); }
        [[nodiscard]] AudioOutputChanges Update() override { return device_->Update(); }

    private:
        void Render(const AudioOutputBlock& block) noexcept override
        {
            source_->Render(block);
            const std::size_t count = listened_.count.load(std::memory_order_relaxed);
            if (count >= listened_.lines.size())
                return;
            const std::int64_t ticks = block.performanceCounterTicks;
            const std::int64_t heard = ticks / listened_.ticksPerSecond * rate_ + ticks % listened_.ticksPerSecond * rate_ / listened_.ticksPerSecond +
                                       block.latencyFrames + block.frames;
            listened_.lines[count] = heard - static_cast<std::int64_t>(listened_.backend->DspClock());
            listened_.count.store(count + 1, std::memory_order_release);
        }

        // The test's; it outlives the backend and its outputs.
        Listened& listened_;
        std::unique_ptr<IAudioOutput> device_ = CreateEngineAudioOutput(AudioOutputBackend::Wasapi);
        IAudioOutputSource* source_{}; // style-allow(raw-pointer-member): borrowed from Start until the device stops
        std::int64_t rate_{};
    };

    // Through WASAPI on this PC's devices, with a quiet tone. The backend is used directly: AudioSystem refuses a
    // change of the buffer while the Client holds a clip or a voice.
    void ThisComputersDevices()
    {
        {
            AudioSystem audio;
            AudioConfig config;
            config.dspBufferLength = 480;
            Expect(audio.Initialize(config, CreateMixerAudioBackend, CreateMixerAudioClipBackend), "initialize");
            if (audio.ActiveOutput() != AudioOutputBackend::Wasapi)
            {
                std::cout << "This PC has no playback device that opens; the device part was skipped.\n";
                return;
            }
            Require(audio.DriverCount() >= 1 && audio.ActiveDriverIndex() == 0, "The default device must be in use and first in the list.");
            for (int update = 0; update < 100; ++update)
            {
                audio.Update();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const AudioClockSnapshot snapshot = audio.CaptureClockSnapshot();
            Require(snapshot.outputLatencyFrames > 0, "A device has a latency, and the clock snapshot must carry it.");
            std::cout << "  latency in the clock snapshot: " << snapshot.outputLatencyFrames << " frames at " << audio.SampleRate() << " Hz\n";
        }

        constexpr double Loudness = 0.05;
        // A minute: the part with another program's stream waits for the audio engine twice.
        std::vector<std::int16_t> tone(static_cast<std::size_t>(Rate) * 2 * 60);
        for (std::size_t frame = 0; frame < tone.size() / 2; ++frame)
        {
            const double sample = Loudness * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(frame) / Rate);
            tone[frame * 2] = tone[frame * 2 + 1] = static_cast<std::int16_t>(sample * 32767.0);
        }
        const TemporaryWave wave("mixer-device-tone", 2, Rate, tone);

        Listened listened;
        const std::unique_ptr<IAudioBackend> backend = CreateMixerAudioBackendWith([&listened](const AudioOutputBackend kind) -> std::unique_ptr<IAudioOutput> {
            if (kind == AudioOutputBackend::Wasapi)
                return std::make_unique<ListeningOutput>(listened);
            return CreateEngineAudioOutput(kind);
        });
        listened.backend = backend.get();
        AudioConfig config;
        config.dspBufferLength = 480;
        Expect(backend->Initialize(config), "initialize the backend");
        const auto report = [&backend] {
            for (const std::string& line : backend->TakeRecords())
                std::cout << "  " << line << '\n';
        };
        auto loaded = CreateMixerAudioClipBackend(*backend, wave.path, AudioLoadMode::Sample);
        Require(std::holds_alternative<std::unique_ptr<IAudioClipBackend>>(loaded), "The tone must load.");
        const std::unique_ptr<IAudioClipBackend> clip = std::move(std::get<std::unique_ptr<IAudioClipBackend>>(loaded));
        static_cast<void>(clip->Poll());
        auto played = clip->Play(AudioPlaybackSettings{}, nullptr);
        Require(std::holds_alternative<std::unique_ptr<IAudioVoiceBackend>>(played), "The tone must play.");
        const std::unique_ptr<IAudioVoiceBackend> voice = std::move(std::get<std::unique_ptr<IAudioVoiceBackend>>(played));

        // How far the clock moves in a wait, as a part of the system clock's time.
        const auto pace = [&backend](const int milliseconds) {
            const std::uint64_t before = backend->DspClock();
            const auto since = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() < since + std::chrono::milliseconds(milliseconds))
            {
                backend->Update();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
            return static_cast<double>(backend->DspClock() - before) / (seconds * backend->SampleRate());
        };
        const double first = pace(500);
        Require(first > 0.9 && first < 1.1, "The clock must run at the device's pace, not " + std::to_string(first) + " of it.");
        report();
        // Where the tone is heard before anything changes, by the blocks of the last 200 ms.
        const std::size_t settled = listened.count.load(std::memory_order_acquire);
        static_cast<void>(pace(200));
        const std::int64_t lineBefore = listened.Line(settled);
        // What the device may be off while it guesses its latency: 2.5 ms.
        const std::int64_t tolerance = backend->SampleRate() / 400;
        const auto requireHeardAsBefore = [&](const char* const when) {
            // Past the quarter of a second after which a stream is checked.
            static_cast<void>(pace(500));
            const std::size_t from = listened.count.load(std::memory_order_acquire);
            static_cast<void>(pace(200));
            const std::int64_t moved = listened.Line(from) - lineBefore;
            std::cout << "  " << when << ": the tone is heard " << moved << " frames from where it was\n";
            Require(std::abs(moved) <= tolerance, std::string("The tone must be heard when it was before, ") + when + ": it moved by " +
                                                      std::to_string(moved) + " frames.");
        };

        // The small buffer and back, another device and back, NoSound and back: the tone lives, the rate stays (the
        // voice is live) and the clock keeps its pace.
        const int rate = backend->SampleRate();
        const std::uint64_t clockBefore = backend->DspClock();
        const auto timeBefore = std::chrono::steady_clock::now();
        for (const std::uint32_t block : {128U, 480U, 128U, 480U})
        {
            Expect(backend->SetDspBufferSize(block, 4), "another block length");
            static_cast<void>(pace(60));
            std::cout << "  asked for blocks of " << block << ": blocks of " << backend->DspBufferLength() << ", latency "
                      << backend->OutputLatencyFrames() << " frames\n";
        }
        requireHeardAsBefore("after four changes of the buffer");
        Expect(backend->SetDspBufferSize(128U, 4), "the small buffer");
        requireHeardAsBefore("on the small buffer");
        const int other = backend->DriverCount() - 1;
        if (other > 0)
        {
            const std::optional<std::string> failed = backend->SetOutputDriver(other);
            std::cout << "  device " << other << ": " << (failed ? *failed : std::string("opened")) << '\n';
            static_cast<void>(pace(120));
            Expect(backend->SetOutputDriver(0), "back to the default device");
            requireHeardAsBefore("after another device");
        }
        Expect(backend->SetOutputBackend(AudioOutputBackend::NoSound), "to NoSound");
        static_cast<void>(pace(100));
        Expect(backend->SetOutputBackend(AudioOutputBackend::Automatic), "back to the device");
        Require(backend->ActiveOutput() == AudioOutputBackend::Wasapi, "Automatic must open the device again.");
        requireHeardAsBefore("after NoSound");
        // Buffers in quick succession, without a frame in between.
        for (int change = 0; change < 12; ++change)
            Expect(backend->SetDspBufferSize(change % 2 == 0 ? 128U : 480U, 4), "buffers in quick succession");
        report();

        Require(voice->IsPlaying(), "The tone must have lived through every change.");
        Require(backend->SampleRate() == rate, "The rate must stay while the tone plays.");
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - timeBefore).count();
        const double moved = static_cast<double>(backend->DspClock() - clockBefore) / rate;
        std::cout << "  through the changes the clock moved " << moved << " s in " << seconds << " s\n";
        requireHeardAsBefore("after 12 buffers in quick succession");

        // Another program's stream on the same device, with blocks of 128 frames: opening it makes the audio engine
        // run at a shorter period, and some ten seconds after it closed the engine goes back. Both move the sound
        // of the stream that plays; neither may stay.
        Expect(backend->SetDspBufferSize(480U, 4), "the usual buffer");
        static_cast<void>(pace(600));
        report();
        for (int round = 0; round < 2; ++round)
        {
            SilentSource silence;
            const std::unique_ptr<IAudioOutput> another = CreateEngineAudioOutput(AudioOutputBackend::Wasapi);
            const auto anotherOpened = another->Open(AudioOutputRequest{std::nullopt, std::nullopt, 128U});
            Require(std::holds_alternative<AudioOutputStream>(anotherOpened), "Another stream must open on the device.");
            Expect(another->Start(silence), "start the other stream");
            static_cast<void>(pace(1000));
            another->Stop();
            another->Close();
            requireHeardAsBefore("with another stream of 128-frame blocks opened and closed");
            static_cast<void>(pace(11000));
            requireHeardAsBefore("11 s after it closed");
            report();
        }
        Require(voice->IsPlaying(), "The tone must have lived through the other stream.");
        const double last = pace(500);
        Require(last > 0.9 && last < 1.1, "The clock must keep its pace after the changes, not " + std::to_string(last) + " of it.");
    }
}

int TestMixerDevices()
{
    try
    {
        AutomaticPlaysOnTheDefaultDevice();
        TheDefaultDeviceIsFollowed();
        AChosenDeviceStays();
        NoSoundStandsInAndGivesWay();
        AStandInIsTriedAgainShortlyAfter();
        AFailedChangeGoesBack();
        ADeviceHeldAloneCanBeOpenedAgain();
        ThePlayingRateIsKept();
        AKindWithoutAnOutputIsRefused();
        ChangesInQuickSuccession();
        ASlowerDeviceIsHeardAtTheSameTime();
        GuessedLatenciesDoNotAddUp();
        TheEstimatedClockWaitsToo();
        AShiftWhilePlayingIsMadeUpFor();
        ThisComputersDevices();
        std::cout << "Mixer devices passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Mixer devices failed: " << error.what() << '\n';
        return 1;
    }
}

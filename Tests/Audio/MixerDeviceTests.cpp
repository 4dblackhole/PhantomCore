#include "MixerDeviceTests.h"

#include "TemporaryWave.h"

#include "PhantomCore.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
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
    // The longest buffer a stream is closed with: NoSound's.
    constexpr double BufferSeconds = 0.1;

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
    class SteeredOutput final : public IAudioOutput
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
            world_.held.push_back(name_);
            world_.opened.push_back(name_);
            return stream;
        }

        [[nodiscard]] std::optional<std::string> Start(IAudioOutputSource& source) override { return pace_->Start(source); }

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
        // The test's; it outlives the backend and its outputs.
        DeviceWorld& world_;
        std::unique_ptr<IAudioOutput> pace_ = CreateNoSoundAudioOutput();
        // The device that is open; empty while closed.
        std::string name_;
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
            Run(50);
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

        // Ten seconds of silence: the voice only has to live.
        TemporaryWave wave{"mixer-device", 2, Rate, std::vector<std::int16_t>(static_cast<std::size_t>(Rate) * 20)};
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
        // The clock never falls behind the system clock: every gap between two streams was counted. It runs ahead by
        // what the streams had mixed into their buffers when they were closed, which nobody heard.
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - timeBefore).count();
        const double moved = static_cast<double>(stage.backend->DspClock() - clockBefore) / Rate;
        const double ahead = static_cast<double>(stage.world.requests.size()) * BufferSeconds;
        Require(moved > seconds - 0.05 && moved < seconds + ahead, "The clock must not fall behind the system clock: it moved " +
                                                                       std::to_string(moved) + " s in " + std::to_string(seconds) + " s.");
        std::cout << "Device changes: " << stage.world.requests.size() << " opens in " << Rounds << " rounds, " << seconds
                  << " s, the clock moved " << moved << " s.\n";
    }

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
        std::vector<std::int16_t> tone(static_cast<std::size_t>(Rate) * 2 * 8);
        for (std::size_t frame = 0; frame < tone.size() / 2; ++frame)
        {
            const double sample = Loudness * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(frame) / Rate);
            tone[frame * 2] = tone[frame * 2 + 1] = static_cast<std::int16_t>(sample * 32767.0);
        }
        const TemporaryWave wave("mixer-device-tone", 2, Rate, tone);

        const std::unique_ptr<IAudioBackend> backend = CreateMixerAudioBackend();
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
        const int other = backend->DriverCount() - 1;
        if (other > 0)
        {
            const std::optional<std::string> failed = backend->SetOutputDriver(other);
            std::cout << "  device " << other << ": " << (failed ? *failed : std::string("opened")) << '\n';
            static_cast<void>(pace(120));
            Expect(backend->SetOutputDriver(0), "back to the default device");
        }
        Expect(backend->SetOutputBackend(AudioOutputBackend::NoSound), "to NoSound");
        static_cast<void>(pace(100));
        Expect(backend->SetOutputBackend(AudioOutputBackend::Automatic), "back to the device");
        Require(backend->ActiveOutput() == AudioOutputBackend::Wasapi, "Automatic must open the device again.");
        // Buffers in quick succession, without a frame in between.
        for (int change = 0; change < 12; ++change)
            Expect(backend->SetDspBufferSize(change % 2 == 0 ? 128U : 480U, 4), "buffers in quick succession");
        static_cast<void>(pace(300));
        report();

        Require(voice->IsPlaying(), "The tone must have lived through every change.");
        Require(backend->SampleRate() == rate, "The rate must stay while the tone plays.");
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - timeBefore).count();
        const double moved = static_cast<double>(backend->DspClock() - clockBefore) / rate;
        std::cout << "  through the changes the clock moved " << moved << " s in " << seconds << " s\n";
        // 20 streams were closed with what they had mixed ahead; the clock is ahead by that and never behind.
        Require(moved > seconds - 0.05 && moved < seconds + 20 * BufferSeconds,
                "The clock must not fall behind the system clock across the changes.");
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

#include "MixerBackendTests.h"

#include "TemporaryWave.h"

#include "PhantomCore.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numbers>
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
    constexpr float Amplitude = 0.5F;
    // A sample below this is silence when looking for where a sound starts.
    constexpr float Audible = 0.01F;
    // A difference above this (-60 dBFS) counts as one a listener could notice.
    constexpr float Noticeable = 0.001F;
    // Frames after a change that are compared apart: both mixers ramp there, each its own way.
    constexpr std::uint64_t TransitionFrames = 1024;

    void Require(const bool condition, const std::string& message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    class MixRecord final : public IAudioMixObserver
    {
    public:
        void OnMixed(const std::span<const float> samples, const std::uint32_t channels) noexcept override
        {
            stereo &= channels == 2;
            mixed.insert(mixed.end(), samples.begin(), samples.end());
        }
        [[nodiscard]] std::size_t Frames() const noexcept { return mixed.size() / 2; }
        std::vector<float> mixed;
        bool stereo{true};
    };

    // Declared so that the voice, bus and clip go before the audio system, and the record after it.
    struct Rig
    {
        MixRecord record;
        AudioSystem audio;
        std::unique_ptr<AudioClip> clip;
        std::unique_ptr<AudioBus> bus;
        std::unique_ptr<AudioVoice> voice;
        // The clock and the recorded frame the script's time 0 is.
        std::uint64_t origin{};
        std::size_t originFrame{};
    };

    void Start(Rig& rig, const bool mixer, const AudioOutputBackend output, const int voices)
    {
        AudioConfig config;
        config.preferredBackend = output;
        config.dspBufferLength = Block;
        config.maxVirtualChannels = voices;
        config.mixObserver = &rig.record;
        const auto failed = mixer ? rig.audio.Initialize(config, CreateMixerAudioBackend, CreateMixerAudioClipBackend)
                                  : rig.audio.Initialize(config, CreateFmodAudioBackend, CreateFmodAudioClipBackend);
        if (failed)
            throw std::runtime_error(*failed);
    }

    void Load(Rig& rig, const std::filesystem::path& path, const AudioLoadMode mode)
    {
        auto loaded = rig.audio.LoadSound(path, mode);
        if (const std::string* const reason = std::get_if<std::string>(&loaded))
            throw std::runtime_error("The sound did not load: " + *reason);
        rig.clip = std::move(std::get<std::unique_ptr<AudioClip>>(loaded));
    }

    void Play(Rig& rig, const AudioPlaybackSettings& settings)
    {
        auto voice = rig.clip->Play(settings, rig.bus.get());
        if (const std::string* const reason = std::get_if<std::string>(&voice))
            throw std::runtime_error("The sound did not play: " + *reason);
        rig.voice = std::move(std::get<std::unique_ptr<AudioVoice>>(voice));
    }

    void Expect(const std::optional<std::string>& failed, const char* const what)
    {
        if (failed)
            throw std::runtime_error(std::string(what) + ": " + *failed);
    }

    // A cosine on every channel, a fifth apart, so a sound's first sample is its loudest and channels differ.
    [[nodiscard]] std::vector<std::int16_t> Tone(const std::uint16_t channels, const std::uint32_t rate)
    {
        std::vector<std::int16_t> samples(static_cast<std::size_t>(rate) * channels);
        for (std::size_t frame = 0; frame < rate; ++frame)
        {
            for (std::uint16_t channel = 0; channel < channels; ++channel)
            {
                const double hertz = 1000.0 * std::pow(1.5, channel);
                const double value = std::cos(2.0 * std::numbers::pi * hertz * static_cast<double>(frame) / rate);
                samples[frame * channels + channel] = static_cast<std::int16_t>(value * Amplitude * 32767.0);
            }
        }
        return samples;
    }

    struct Scenario
    {
        const char* name;
        std::uint16_t channels;
        std::uint32_t rate;
        AudioLoadMode mode;
        // Called before each update, with the block about to be mixed.
        std::function<void(Rig&, std::uint32_t)> step;
        // Script times (frames) where something changes.
        std::vector<std::uint64_t> changes;
    };
    constexpr std::uint32_t ScenarioBlocks = 60;

    [[nodiscard]] AudioPlaybackSettings At(const Rig& rig, const std::uint64_t time)
    {
        AudioPlaybackSettings settings;
        settings.startDspClock = rig.origin + time;
        return settings;
    }

    // The stereo frames the script made, from its time 0.
    [[nodiscard]] std::vector<float> Run(const Scenario& scenario, const bool mixer)
    {
        const TemporaryWave wave(std::string("parity-") + (mixer ? "m" : "f"), scenario.channels, scenario.rate,
                                 Tone(scenario.channels, scenario.rate));
        Rig rig;
        Start(rig, mixer, AudioOutputBackend::Offline, 64);
        Require(rig.audio.SampleRate() == Rate, "Offline must open at 48000 Hz.");
        Load(rig, wave.path, scenario.mode);
        rig.audio.Update();
        rig.origin = rig.audio.CaptureClockSnapshot().dspClock;
        rig.originFrame = rig.record.Frames();
        for (std::uint32_t block = 0; block < ScenarioBlocks; ++block)
        {
            scenario.step(rig, block);
            rig.audio.Update();
        }
        Require(rig.record.stereo, "The mix must be stereo.");
        const auto first = rig.record.mixed.begin() + static_cast<std::ptrdiff_t>(rig.originFrame * 2);
        std::vector<float> made(first, first + static_cast<std::ptrdiff_t>(ScenarioBlocks) * Block * 2);
        rig.voice.reset();
        rig.bus.reset();
        rig.clip.reset();
        return made;
    }

    [[nodiscard]] double Decibels(const float value)
    {
        return value > 0.0F ? 20.0 * std::log10(static_cast<double>(value)) : -200.0;
    }

    [[nodiscard]] long long Onset(const std::vector<float>& made)
    {
        for (std::size_t frame = 0; frame < made.size() / 2; ++frame)
        {
            if (std::abs(made[frame * 2]) > Audible || std::abs(made[frame * 2 + 1]) > Audible)
                return static_cast<long long>(frame);
        }
        return -1;
    }

    struct Difference
    {
        long long fmodOnset{}, mixerOnset{};
        // The largest difference away from the changes, and near them.
        float steady{}, changing{};
        // Frames that differ noticeably.
        std::size_t noticeable{};
        float fmodPeak{}, mixerPeak{};
    };

    [[nodiscard]] Difference Compare(const Scenario& scenario, const std::vector<float>& fmod,
                                     const std::vector<float>& mixer)
    {
        Difference difference{Onset(fmod), Onset(mixer)};
        for (std::size_t frame = 0; frame < fmod.size() / 2; ++frame)
        {
            const float left = std::abs(fmod[frame * 2] - mixer[frame * 2]);
            const float right = std::abs(fmod[frame * 2 + 1] - mixer[frame * 2 + 1]);
            const float off = std::max(left, right);
            const bool nearChange = std::ranges::any_of(scenario.changes, [frame](const std::uint64_t change)
            {
                return frame + 16 >= change && frame < change + TransitionFrames;
            });
            (nearChange ? difference.changing : difference.steady) =
                std::max(nearChange ? difference.changing : difference.steady, off);
            difference.noticeable += off > Noticeable ? 1 : 0;
            difference.fmodPeak = std::max(difference.fmodPeak, std::abs(fmod[frame * 2]));
            difference.mixerPeak = std::max(difference.mixerPeak, std::abs(mixer[frame * 2]));
        }
        return difference;
    }

    [[nodiscard]] std::vector<Scenario> Scenarios()
    {
        const auto scheduled = [](Rig& rig, const std::uint32_t block)
        {
            if (block == 0)
                Play(rig, At(rig, 1000));
        };
        std::vector<Scenario> scenarios;
        scenarios.push_back({"scheduled start, stereo 48000", 2, 48000, AudioLoadMode::Sample, scheduled, {1000}});
        scenarios.push_back({"scheduled start, mono 48000", 1, 48000, AudioLoadMode::Sample, scheduled, {1000}});
        scenarios.push_back({"scheduled start, six channels", 6, 48000, AudioLoadMode::Sample, scheduled, {1000}});
        scenarios.push_back({"resampled from 44100", 2, 44100, AudioLoadMode::Sample, scheduled, {1000}});
        scenarios.push_back({"stream, scheduled start", 2, 48000, AudioLoadMode::Stream, scheduled, {1000}});
        scenarios.push_back({"start at once", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block == 2)
                                     Play(rig, AudioPlaybackSettings{});
                             },
                             {2 * Block}});
        scenarios.push_back({"start position 250 ms", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block != 0)
                                     return;
                                 AudioPlaybackSettings settings = At(rig, 1000);
                                 settings.startPositionMicroseconds = 250'000;
                                 Play(rig, settings);
                             },
                             {1000}});
        scenarios.push_back({"end clock", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block != 0)
                                     return;
                                 AudioPlaybackSettings settings = At(rig, 1000);
                                 settings.endDspClock = rig.origin + 5000;
                                 Play(rig, settings);
                             },
                             {1000, 5000}});
        scenarios.push_back({"pitch 1.5", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block != 0)
                                     return;
                                 AudioPlaybackSettings settings = At(rig, 1000);
                                 settings.pitch = 1.5F;
                                 Play(rig, settings);
                             },
                             {1000}});
        scenarios.push_back({"volume change", 2, 48000, AudioLoadMode::Sample,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block == 20)
                                     Expect(rig.voice->SetVolume(0.25F), "volume");
                             },
                             {1000, 20 * Block}});
        scenarios.push_back({"pause and resume", 2, 48000, AudioLoadMode::Sample,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block == 20)
                                     Expect(rig.voice->SetPaused(true), "pause");
                                 if (block == 30)
                                     Expect(rig.voice->SetPaused(false), "resume");
                             },
                             {1000, 20 * Block, 30 * Block}});
        scenarios.push_back({"stop", 2, 48000, AudioLoadMode::Sample,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block == 20)
                                     Expect(rig.voice->Stop(), "stop");
                             },
                             {1000, 20 * Block}});
        scenarios.push_back({"sample restart (tail goes on)", 2, 48000, AudioLoadMode::Sample,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block == 20)
                                     Expect(rig.voice->Restart(At(rig, 21 * Block), nullptr), "restart");
                             },
                             {1000, 21 * Block}});
        scenarios.push_back({"stream restart (place moves)", 2, 48000, AudioLoadMode::Stream,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block != 20)
                                     return;
                                 AudioPlaybackSettings settings;
                                 settings.startPositionMicroseconds = 500'000;
                                 Expect(rig.voice->Restart(settings, nullptr), "restart");
                             },
                             {1000, 20 * Block}});
        scenarios.push_back({"bus volume and mute", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block == 0)
                                 {
                                     auto bus = rig.audio.CreateBus("test", nullptr);
                                     Require(std::holds_alternative<std::unique_ptr<AudioBus>>(bus), "A bus must be made.");
                                     rig.bus = std::move(std::get<std::unique_ptr<AudioBus>>(bus));
                                     Play(rig, At(rig, 1000));
                                 }
                                 if (block == 20)
                                     Expect(rig.bus->SetVolume(0.5F), "bus volume");
                                 if (block == 30)
                                     Expect(rig.bus->SetMuted(true), "mute");
                                 if (block == 40)
                                     Expect(rig.bus->SetMuted(false), "unmute");
                             },
                             {1000, 20 * Block, 30 * Block, 40 * Block}});
        return scenarios;
    }

    // Runs every script through both backends and prints how far the mixes are apart. What the two are known to do
    // alike is required; the rest is a number to read.
    void CompareWithFmod()
    {
        std::cout << std::fixed << std::setprecision(1);
        for (const Scenario& scenario : Scenarios())
        {
            const std::vector<float> fmod = Run(scenario, false);
            const std::vector<float> mixer = Run(scenario, true);
            const Difference difference = Compare(scenario, fmod, mixer);
            std::cout << "parity | " << scenario.name << " | onset FMOD " << difference.fmodOnset << ", mixer "
                      << difference.mixerOnset << " | steady " << Decibels(difference.steady) << " dBFS | near changes "
                      << Decibels(difference.changing) << " dBFS | frames over -60 dBFS " << difference.noticeable
                      << " | peak FMOD " << Decibels(difference.fmodPeak) << ", mixer " << Decibels(difference.mixerPeak)
                      << " dBFS\n";
        }
    }

    // A scheduled sound starts on its sample with the file's own values.
    void ScheduledStartIsExact()
    {
        const Scenario scenario{"exact", 2, 48000, AudioLoadMode::Sample,
                                [](Rig& rig, const std::uint32_t block)
                                {
                                    if (block == 0)
                                        Play(rig, At(rig, 1000));
                                },
                                {1000}};
        const std::vector<float> made = Run(scenario, true);
        Require(Onset(made) == 1000, "A scheduled sound must start on its sample, not at " + std::to_string(Onset(made)));
        const std::vector<std::int16_t> tone = Tone(2, 48000);
        for (std::size_t sample = 0; sample < 4000; ++sample)
        {
            const float wanted = static_cast<float>(tone[sample]) / 32768.0F;
            Require(std::abs(made[1000 * 2 + sample] - wanted) < 1e-4F, "The file's samples must come out unchanged.");
        }
    }

    void LimitsAndLifetimes()
    {
        const TemporaryWave wave("mixer-limits", 2, 48000, Tone(2, 48000));
        constexpr int Voices = 8;
        Rig rig;
        Start(rig, true, AudioOutputBackend::Offline, Voices);
        Require(rig.audio.BackendName() == "Mixer" && rig.audio.DriverCount() == 0, "The mixer backend must be in use.");
        Load(rig, wave.path, AudioLoadMode::Sample);

        // All voices in use: the next is refused with a reason and the others go on.
        std::vector<std::unique_ptr<AudioVoice>> voices;
        for (int index = 0; index < Voices; ++index)
        {
            auto voice = rig.clip->Play(AudioPlaybackSettings{}, nullptr);
            Require(std::holds_alternative<std::unique_ptr<AudioVoice>>(voice), "A voice within the limit must start.");
            voices.push_back(std::move(std::get<std::unique_ptr<AudioVoice>>(voice)));
        }
        auto refused = rig.clip->Play(AudioPlaybackSettings{}, nullptr);
        Require(std::holds_alternative<std::string>(refused), "A voice past the limit must be refused.");
        rig.audio.Update();
        Require(std::ranges::all_of(voices, [](const auto& voice) { return voice->IsPlaying(); }),
                "The voices that were sounding must go on.");

        // Stopped voices give their places back: starting and stopping far more often than the limit never fails.
        voices.clear();
        rig.audio.Update();
        for (int round = 0; round < 5000; ++round)
        {
            Play(rig, AudioPlaybackSettings{});
            Expect(rig.voice->Stop(), "stop");
            Require(!rig.voice->IsPlaying(), "A stopped voice must not be playing.");
            rig.audio.Update();
        }

        // The same sound started again and again: two places sound at most, and nothing is refused.
        Play(rig, AudioPlaybackSettings{});
        for (int round = 0; round < 5000; ++round)
        {
            Expect(rig.voice->Restart(AudioPlaybackSettings{}, nullptr), "restart");
            Require(rig.voice->SoundingChannels() <= 2, "A sample must sound in two places at most.");
            if (round % 3 == 0)
                rig.audio.Update();
        }
        rig.audio.Update();
        Require(rig.voice->SoundingChannels() == 2, "The earlier start's tail must go on.");

        // Releasing the clip stops its sounds.
        rig.clip.reset();
        rig.audio.Update();
        rig.audio.Update();
        Require(!rig.voice->IsPlaying(), "Releasing a clip must stop its sounds.");

        // What outlives the audio system answers with a reason.
        Load(rig, wave.path, AudioLoadMode::Stream);
        auto bus = rig.audio.CreateBus("late", nullptr);
        Require(std::holds_alternative<std::unique_ptr<AudioBus>>(bus), "A bus must be made.");
        rig.bus = std::move(std::get<std::unique_ptr<AudioBus>>(bus));
        Play(rig, AudioPlaybackSettings{});
        rig.audio.Shutdown();
        Require(!rig.voice->IsPlaying(), "No voice plays after the shutdown.");
        Require(rig.bus->SetVolume(0.5F).has_value(), "A bus must refuse a call after the shutdown.");
        Require(std::holds_alternative<std::string>(rig.clip->Play(AudioPlaybackSettings{}, nullptr)),
                "A clip must refuse to play after the shutdown.");
    }

    void LoadingAndStretch()
    {
        const TemporaryWave wave("mixer-load", 2, 44100, Tone(2, 44100));
        Rig rig;
        Start(rig, true, AudioOutputBackend::Offline, 64);

        // An async load is ready after some polls, and its duration is the file's.
        Load(rig, wave.path, AudioLoadMode::StreamAsyncBuffered);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < deadline)
        {
            const AudioClipStatus status = rig.clip->Poll();
            Require(std::holds_alternative<AudioClipLoadState>(status), "The load must not fail.");
            if (std::get<AudioClipLoadState>(status) != AudioClipLoadState::Loading)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto duration = rig.clip->GetDurationMicroseconds();
        Require(std::holds_alternative<std::uint64_t>(duration) && std::get<std::uint64_t>(duration) == 1'000'000,
                "A one-second file must be one second long.");

        // A stretched clip keeps the source's duration and takes places in the source's time.
        Load(rig, wave.path, AudioLoadMode::Stream);
        Require(rig.clip->PrepareTimeStretch(1.25).has_value(), "A polled clip must refuse a stretch.");
        auto unpolled = rig.audio.LoadSound(wave.path, AudioLoadMode::StreamAsync);
        Require(std::holds_alternative<std::unique_ptr<AudioClip>>(unpolled), "The clip must be made.");
        rig.clip = std::move(std::get<std::unique_ptr<AudioClip>>(unpolled));
        Expect(rig.clip->PrepareTimeStretch(1.25), "stretch");
        while (std::chrono::steady_clock::now() < deadline)
        {
            const AudioClipStatus status = rig.clip->Poll();
            Require(std::holds_alternative<AudioClipLoadState>(status), "The stretched load must not fail.");
            if (std::get<AudioClipLoadState>(status) != AudioClipLoadState::Loading)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto stretched = rig.clip->GetDurationMicroseconds();
        Require(std::holds_alternative<std::uint64_t>(stretched) && std::get<std::uint64_t>(stretched) == 1'000'000,
                "A stretched clip keeps the source's duration.");
        AudioPlaybackSettings late;
        late.startPositionMicroseconds = 900'000;
        Play(rig, late);
        late.startPositionMicroseconds = 1'000'000;
        Require(std::holds_alternative<std::string>(rig.clip->Play(late, nullptr)), "A place at the end must be refused.");

        // A cancelled load fails with the cancel reason and publishes nothing.
        auto cancelled = rig.audio.LoadSound(wave.path, AudioLoadMode::SampleAsync);
        Require(std::holds_alternative<std::unique_ptr<AudioClip>>(cancelled), "The clip must be made.");
        const auto clip = std::move(std::get<std::unique_ptr<AudioClip>>(cancelled));
        Require(clip->CancelLoading(), "A loading clip can be cancelled.");
        AudioClipStatus status = clip->Poll();
        while (std::holds_alternative<AudioClipLoadState>(status) && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            status = clip->Poll();
        }
        Require(std::holds_alternative<std::string>(status), "A cancelled load must end with a reason.");
    }

    // A request for a device output ends at NoSound, which mixes by itself at the clock's pace.
    void DeviceRequestFallsBack()
    {
        Rig rig;
        Start(rig, true, AudioOutputBackend::Wasapi, 64);
        Require(rig.audio.ActiveOutput() == AudioOutputBackend::NoSound, "A device request must fall back to NoSound.");
        const std::uint64_t before = rig.audio.CaptureClockSnapshot().dspClock;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        rig.audio.Update();
        const std::uint64_t mixed = rig.audio.CaptureClockSnapshot().dspClock - before;
        Require(mixed > 4000 && mixed < 30000, "NoSound must mix at the clock's pace, not " + std::to_string(mixed) + " frames in 200 ms.");
        Expect(rig.audio.SetOutputBackend(AudioOutputBackend::Offline), "to Offline");
        Require(rig.audio.ActiveOutput() == AudioOutputBackend::Offline, "The output must change to Offline.");
    }
}

int TestMixerBackend()
{
    try
    {
        ScheduledStartIsExact();
        LimitsAndLifetimes();
        LoadingAndStretch();
        DeviceRequestFallsBack();
        CompareWithFmod();
        std::cout << "Mixer backend passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Mixer backend failed: " << error.what() << '\n';
        return 1;
    }
}

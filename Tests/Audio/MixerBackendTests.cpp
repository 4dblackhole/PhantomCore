#include "MixerBackendTests.h"

#include "TemporaryWave.h"

#include "PhantomCore.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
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
        const auto failed = mixer ? rig.audio.Initialize(config, CreatePhantomAudioBackend, CreatePhantomAudioClipBackend)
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
        // The most the two backends may differ, in dBFS: away from the changes, and near them (0: only reported).
        double steadyLimit{-90.0};
        double changingLimit{0.0};
    };
    // The same samples from both backends.
    constexpr double SameSamples = -90.0;
    // Linear interpolation against a windowed sinc on a 1 kHz and a 1.5 kHz tone at half scale.
    constexpr double ResampledLimit = -45.0;
    // Two 64-frame ramps that start on the same frame.
    constexpr double RampLimit = -40.0;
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
        scenarios.back().changingLimit = SameSamples;
        scenarios.push_back({"scheduled start, mono 48000", 1, 48000, AudioLoadMode::Sample, scheduled, {1000}});
        scenarios.back().changingLimit = SameSamples;
        scenarios.push_back({"scheduled start, six channels", 6, 48000, AudioLoadMode::Sample, scheduled, {1000}});
        scenarios.back().changingLimit = SameSamples;
        // FMOD resamples by linear interpolation and the mixer with a windowed sinc, so these two differ by the
        // error of the interpolation.
        scenarios.push_back({"resampled from 44100", 2, 44100, AudioLoadMode::Sample, scheduled, {1000}});
        scenarios.back().steadyLimit = ResampledLimit;
        scenarios.push_back({"stream, scheduled start", 2, 48000, AudioLoadMode::Stream, scheduled, {1000}});
        scenarios.back().changingLimit = SameSamples;
        scenarios.push_back({"start at once", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block == 2)
                                     Play(rig, AudioPlaybackSettings{});
                             },
                             {2 * Block}});
        scenarios.back().changingLimit = SameSamples;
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
        scenarios.back().changingLimit = SameSamples;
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
        scenarios.back().steadyLimit = ResampledLimit;
        scenarios.push_back({"volume change", 2, 48000, AudioLoadMode::Sample,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block == 20)
                                     Expect(rig.voice->SetVolume(0.25F), "volume");
                             },
                             {1000, 20 * Block}});
        scenarios.back().changingLimit = RampLimit;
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
        scenarios.back().changingLimit = SameSamples;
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
        scenarios.back().changingLimit = SameSamples;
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
        scenarios.back().changingLimit = RampLimit;
        return scenarios;
    }

    // Runs every script through both backends and prints how far the mixes are apart. What the two are known to do
    // alike is required; the rest is a number to read.
    void Dump(const char* const folder, const char* const backend, const Scenario& scenario,
              const std::vector<float>& made)
    {
        if (folder == nullptr)
            return;
        std::string name = std::string(backend) + "-" + scenario.name + ".f32";
        std::ranges::replace_if(name, [](const char letter) { return letter == ' ' || letter == ',' || letter == '('; }, '_');
        std::erase(name, ')');
        std::ofstream file(std::filesystem::path(folder) / name, std::ios::binary);
        file.write(reinterpret_cast<const char*>(made.data()), static_cast<std::streamsize>(made.size() * sizeof(float)));
    }

    void CompareWithFmod(const char* const dumpFolder)
    {
        std::cout << std::fixed << std::setprecision(1);
        for (const Scenario& scenario : Scenarios())
        {
            const std::vector<float> fmod = Run(scenario, false);
            const std::vector<float> mixer = Run(scenario, true);
            Dump(dumpFolder, "fmod", scenario, fmod);
            Dump(dumpFolder, "mixer", scenario, mixer);
            const Difference difference = Compare(scenario, fmod, mixer);
            std::cout << "parity | " << scenario.name << " | onset FMOD " << difference.fmodOnset << ", mixer "
                      << difference.mixerOnset << " | steady " << Decibels(difference.steady) << " dBFS | near changes "
                      << Decibels(difference.changing) << " dBFS | frames over -60 dBFS " << difference.noticeable
                      << " | peak FMOD " << Decibels(difference.fmodPeak) << ", mixer " << Decibels(difference.mixerPeak)
                      << " dBFS\n";
            const std::string name = scenario.name;
            Require(std::abs(difference.fmodOnset - difference.mixerOnset) <= 2, name + ": the sound must start on the same frame.");
            Require(Decibels(difference.steady) <= scenario.steadyLimit, name + ": the mixes must be alike away from the changes.");
            const bool changesAlike = scenario.changingLimit == 0.0 || Decibels(difference.changing) <= scenario.changingLimit;
            Require(changesAlike, name + ": the mixes must be alike near the changes.");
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
        Require(rig.audio.BackendName() == "PhantomAudio" && rig.audio.DriverCount() == 0, "The mixer backend must be in use.");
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

        // A place at the end is refused, and what plays goes on.
        AudioPlaybackSettings atEnd;
        atEnd.startPositionMicroseconds = 1'000'000;
        Require(rig.voice->Restart(atEnd, nullptr).has_value() && rig.voice->IsPlaying(), "A restart at a sample's end must be refused.");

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
        Require(rig.voice->Restart(atEnd, nullptr).has_value() && rig.voice->IsPlaying(), "A restart at a stream's end must be refused.");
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
    // Counts what was mixed, for a test that watches the output's thread while it runs.
    class SoundCount final : public IAudioMixObserver
    {
    public:
        void OnMixed(const std::span<const float> samples, std::uint32_t) noexcept override
        {
            std::uint64_t sounding = 0;
            for (std::size_t sample = 0; sample + 1 < samples.size(); sample += 2)
                sounding += std::abs(samples[sample]) > Audible ? 1 : 0;
            soundingFrames.fetch_add(sounding, std::memory_order_relaxed);
            frames.fetch_add(samples.size() / 2, std::memory_order_release);
        }
        std::atomic<std::uint64_t> frames{}, soundingFrames{};
    };

    // Polls until the condition holds; false when it does not within two seconds.
    template <class Condition>
    [[nodiscard]] bool WaitFor(Condition condition)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!condition())
        {
            if (std::chrono::steady_clock::now() > deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }

    // A stream voice restarted while the mixer has ended its sound and the Client has not collected that yet: the
    // restart is accepted, so it must sound. No Update runs between the restarts, as in the part of a frame between
    // the mixer ending a sound and the next AudioSystem::Update. Each restart waits until the sound before it was
    // heard and is over, so the count does not depend on how the threads are scheduled.
    void StreamRestartAlwaysSounds()
    {
        // 300 frames, a little more than a block.
        constexpr std::uint32_t ClickFrames = 300;
        const TemporaryWave wave("mixer-click", 2, 48000, std::vector<std::int16_t>(ClickFrames * 2, 8192));
        SoundCount count;
        AudioSystem audio;
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::NoSound;
        config.dspBufferLength = Block;
        config.maxVirtualChannels = 16;
        config.mixObserver = &count;
        Expect(audio.Initialize(config, CreatePhantomAudioBackend, CreatePhantomAudioClipBackend), "initialize");
        auto loaded = audio.LoadSound(wave.path, AudioLoadMode::Stream);
        Require(std::holds_alternative<std::unique_ptr<AudioClip>>(loaded), "The click must load.");
        const std::unique_ptr<AudioClip> clip = std::move(std::get<std::unique_ptr<AudioClip>>(loaded));
        std::unique_ptr<AudioVoice> voice;

        constexpr int Starts = 41;
        int sounded = 0;
        for (int start = 0; start < Starts; ++start)
        {
            const std::uint64_t heardBefore = count.soundingFrames.load();
            if (voice == nullptr)
            {
                auto played = clip->Play(AudioPlaybackSettings{}, nullptr);
                Require(std::holds_alternative<std::unique_ptr<AudioVoice>>(played), "The click must play.");
                voice = std::move(std::get<std::unique_ptr<AudioVoice>>(played));
            }
            else
            {
                Expect(voice->Restart(AudioPlaybackSettings{}, nullptr), "restart");
            }
            if (!WaitFor([&] { return count.soundingFrames.load() > heardBefore; }))
                continue;
            ++sounded;
            // Twice its length later the click is over in the mixer; the Client still takes the voice for live.
            const std::uint64_t over = count.frames.load() + ClickFrames * 2;
            Require(WaitFor([&] { return count.frames.load() >= over; }), "The output must go on mixing.");
        }
        Require(sounded == Starts, "Every accepted start must sound: " + std::to_string(sounded) + " sounds for " + std::to_string(Starts) +
                                       " starts.");
    }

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

    // Notes, block by block, the mixer's clock and the place of the counter sound in the block's last frame, and
    // holds the output's thread still once when told to, as a device that is slow to give way would.
    class TimelineRecord final : public IAudioMixObserver
    {
    public:
        struct Entry
        {
            std::uint64_t clock{};
            // Empty when the last frame is silent or in a ramp.
            std::optional<std::uint64_t> place;
        };

        void OnMixed(const std::span<const float> samples, std::uint32_t) noexcept override
        {
            const std::size_t count = count_.load(std::memory_order_relaxed);
            if (count < entries_.size() && samples.size() >= 2)
            {
                entries_[count] = Entry{backend != nullptr ? backend->DspClock() : 0,
                                        PlaceOf(samples[samples.size() - 2], samples[samples.size() - 1])};
                count_.store(count + 1, std::memory_order_release);
            }
            if (stall_.exchange(0) != 0)
            {
                stalling_.store(true, std::memory_order_release);
                std::this_thread::sleep_for(std::chrono::milliseconds(StallMilliseconds));
            }
        }

        // The entries written so far; they no longer change.
        [[nodiscard]] std::span<const Entry> Entries() const noexcept
        {
            return std::span<const Entry>(entries_).first(count_.load(std::memory_order_acquire));
        }
        // Holds the next block for StallMilliseconds; returns once that block is being held.
        void Stall()
        {
            stalling_.store(false);
            stall_.store(1);
            while (!stalling_.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        static constexpr int StallMilliseconds = 600;
        IAudioBackend* backend{};

    private:
        [[nodiscard]] static std::optional<std::uint64_t> PlaceOf(const float left, const float right) noexcept
        {
            const float low = left * SixteenBitSteps;
            const float high = right * SixteenBitSteps;
            const bool whole = std::abs(low - std::round(low)) < 0.001F && std::abs(high - std::round(high)) < 0.001F;
            if (!whole || low < 0.5F || high < 0.5F)
                return std::nullopt;
            return static_cast<std::uint64_t>(std::llround(high) - 1) * CounterWrap + static_cast<std::uint64_t>(std::llround(low) - 1);
        }

        std::vector<Entry> entries_ = std::vector<Entry>(100000);
        std::atomic<std::size_t> count_{};
        std::atomic<int> stall_{};
        std::atomic<bool> stalling_{};
    };

    [[nodiscard]] std::int64_t Ticks()
    {
        return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // The output is changed while the old stream stands still for StallMilliseconds, as when a device is slow to
    // close. The timeline must move on by that time: the clock stays with the system clock, a sounding voice is
    // where the clock says, and a paused voice keeps its place.
    void OutputChangeKeepsTheTimeline(const bool paused)
    {
        constexpr std::uint32_t Frames = 48000 * 6;
        const TemporaryWave wave("mixer-counter", 2, 48000, Counter(Frames));
        TimelineRecord record;
        const std::unique_ptr<IAudioBackend> backend = CreatePhantomAudioBackend();
        record.backend = backend.get();
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::NoSound;
        config.dspBufferLength = Block;
        config.maxVirtualChannels = 8;
        config.mixObserver = &record;
        Expect(backend->Initialize(config), "initialize");
        auto loaded = CreatePhantomAudioClipBackend(*backend, wave.path, AudioLoadMode::Sample);
        Require(std::holds_alternative<std::unique_ptr<IAudioClipBackend>>(loaded), "The counter sound must load.");
        const std::unique_ptr<IAudioClipBackend> clip = std::move(std::get<std::unique_ptr<IAudioClipBackend>>(loaded));
        static_cast<void>(clip->Poll());

        // Half a second ahead, so the start clock is still to come when the mixer takes the voice.
        const std::uint64_t startClock = backend->DspClock() + Rate / 2;
        AudioPlaybackSettings settings;
        settings.startDspClock = startClock;
        auto played = clip->Play(settings, nullptr);
        Require(std::holds_alternative<std::unique_ptr<IAudioVoiceBackend>>(played), "The counter sound must play.");
        const std::unique_ptr<IAudioVoiceBackend> voice = std::move(std::get<std::unique_ptr<IAudioVoiceBackend>>(played));
        std::this_thread::sleep_for(std::chrono::milliseconds(900));
        if (paused)
            Expect(voice->SetPaused(true), "pause");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const std::size_t beforeChange = record.Entries().size();

        const std::int64_t ticksBefore = Ticks();
        const std::uint64_t clockBefore = backend->DspClock();
        record.Stall();
        Expect(backend->SetDspBufferSize(Block * 2, 4), "change the block length");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const std::int64_t ticksAfter = Ticks();
        const std::uint64_t clockAfter = backend->DspClock();
        backend->Update();
        const std::vector<std::string> records = backend->TakeRecords();
        const std::size_t beforeResume = record.Entries().size();
        if (paused)
            Expect(voice->SetPaused(false), "resume");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const bool playing = voice->IsPlaying();
        backend->Shutdown();

        // The clock moved on with the system clock, the standstill included.
        const double expected = static_cast<double>(ticksAfter - ticksBefore) * Rate / 1'000'000.0;
        const double moved = static_cast<double>(clockAfter - clockBefore);
        constexpr double Tolerance = 0.15 * Rate;
        Require(std::abs(moved - expected) < Tolerance, "The clock must stay with the system clock when the output changes: it moved " +
                                                            std::to_string(moved) + " frames in a time of " + std::to_string(expected) + ".");
        Require(std::ranges::any_of(records, [](const std::string& line) { return line.find("while the output changed") != std::string::npos; }),
                "The engine record must say that the timeline moved on.");
        Require(playing, "The voice must go on when the output changes.");

        const std::span<const TimelineRecord::Entry> entries = record.Entries();
        const auto placed = [](const TimelineRecord::Entry& entry) { return entry.place.has_value(); };
        if (!paused)
        {
            // Every block, before and after: the voice is where the clock says.
            const auto onClock = [startClock](const TimelineRecord::Entry& entry) {
                return !entry.place || *entry.place + startClock + 1 == entry.clock;
            };
            const auto off = std::ranges::find_if_not(entries, onClock);
            const auto told = [&] {
                return "block " + std::to_string(off - entries.begin()) + " of " + std::to_string(entries.size()) + " (the change after block " +
                       std::to_string(beforeChange) + "): place " + std::to_string(off->place.value_or(0)) + ", start clock " +
                       std::to_string(startClock) + ", clock " + std::to_string(off->clock);
            };
            Require(off == entries.end(), "A sounding voice must be where the clock says, also after the output changed: " +
                                              (off == entries.end() ? std::string() : told()) + ".");
            Require(std::ranges::any_of(entries.subspan(beforeResume), placed), "The voice must sound after the output changed.");
            return;
        }
        // The last place before the pause, and the first after the resume.
        std::optional<std::uint64_t> held;
        for (const TimelineRecord::Entry& entry : entries.first(beforeChange))
            held = entry.place ? entry.place : held;
        const std::span<const TimelineRecord::Entry> afterResume = entries.subspan(beforeResume);
        const auto resumed = std::ranges::find_if(afterResume, placed);
        Require(held.has_value() && resumed != afterResume.end(), "The paused voice must sound before the pause and after the resume.");
        Require(std::ranges::none_of(entries.subspan(beforeChange, beforeResume - beforeChange), placed), "A paused voice must be silent.");
        const std::uint64_t before = held.value_or(0);
        const std::uint64_t place = resumed->place.value_or(0);
        Require(place > before && place - before <= Block * 8, "A paused voice must keep its place when the output changes: it went from " +
                                                                   std::to_string(before) + " to " + std::to_string(place) + ".");
    }

    // NoSound mixes at the pace of the system clock, and the output can change to Offline. Devices: --mixer-device.
    void NoSoundKeepsThePace()
    {
        Rig rig;
        Start(rig, true, AudioOutputBackend::NoSound, 64);
        Require(rig.audio.ActiveOutput() == AudioOutputBackend::NoSound, "NoSound must open.");
        const std::uint64_t before = rig.audio.CaptureClockSnapshot().dspClock;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        rig.audio.Update();
        const std::uint64_t mixed = rig.audio.CaptureClockSnapshot().dspClock - before;
        Require(mixed > 4000 && mixed < 30000, "NoSound must mix at the clock's pace, not " + std::to_string(mixed) + " frames in 200 ms.");
        Expect(rig.audio.SetOutputBackend(AudioOutputBackend::Offline), "to Offline");
        Require(rig.audio.ActiveOutput() == AudioOutputBackend::Offline, "The output must change to Offline.");
    }

    // The estimated clock answers from the blocks the stream mixed. A new stream begins the library's clock anew
    // (its ClockEpoch), and the backend must forget the history then: right after the change the snapshot is the raw
    // clock, and it is estimated again once the new stream has a history of its own. The blocks are long (85 ms) so
    // that the new stream cannot have that history yet when the snapshot is taken.
    void TheEstimatedClockBeginsAnewWithTheStream()
    {
        Rig rig;
        Start(rig, true, AudioOutputBackend::NoSound, 8);
        const auto estimated = [&] {
            rig.audio.Update();
            return rig.audio.CaptureClockSnapshot().smoothed;
        };
        Require(WaitFor(estimated), "The clock must be estimated on a stream that plays.");
        Expect(rig.audio.SetDspBufferSize(Block * 16, 4), "another block length");
        Require(!rig.audio.CaptureClockSnapshot().smoothed, "The estimated clock must begin a new history when the stream changed.");
        Require(WaitFor(estimated), "The clock must be estimated again on the new stream.");
    }

    // The mixer backend opens its output again under what plays, so its buffer changes while a clip and a voice live.
    // It tells the output's own length and the lengths that open as asked for. FMOD starts its mixer anew for another
    // buffer, so it refuses one while anything lives.
    void TheBufferChangesUnderWhatPlays()
    {
        const TemporaryWave wave("mixer-buffer", 2, 48000, Tone(2, 48000));
        Rig rig;
        Start(rig, true, AudioOutputBackend::NoSound, 8);
        Require(rig.audio.ChangesDspBufferWhilePlaying(), "The mixer backend must change its buffer while sounds live.");
        const AudioBufferLengths lengths = rig.audio.DspBufferLengths();
        Require(lengths.own > 0 && lengths.Opens(Block) && lengths.Opens(Block * 2),
                "NoSound must tell its own buffer length and take any other.");
        Load(rig, wave.path, AudioLoadMode::Sample);
        Play(rig, AudioPlaybackSettings{});
        const std::uint64_t before = rig.audio.CaptureClockSnapshot().dspClock;
        Expect(rig.audio.SetDspBufferSize(Block * 2, 4), "another buffer under a live voice");
        Require(rig.audio.DspBufferLength() == Block * 2 && rig.voice->IsPlaying(), "The voice must play on with the new buffer.");
        Expect(rig.audio.SetDspBufferSize(AudioOwnDspBufferLength, 4), "the output's own buffer under a live voice");
        Require(rig.audio.DspBufferLength() == lengths.own && rig.voice->IsPlaying(), "The output's own buffer must open and the voice play on.");
        Require(rig.audio.DspBufferLengths().own == lengths.own, "The output's own length must not depend on the buffer that plays.");
        Require(rig.audio.CaptureClockSnapshot().dspClock >= before, "The clock must go on through the changes.");
        Require(rig.audio.SetDspBufferSize(Block, 0).has_value() && rig.audio.DspBufferLength() == lengths.own,
                "A buffer count of 0 must be refused and change nothing.");
        // NoSound has no device to choose, so there is no choice to let go of.
        Expect(rig.audio.UseDefaultOutputDriver(), "the default device with none chosen");

        // The output's own length asked for from the start.
        AudioSystem own;
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::NoSound;
        config.dspBufferLength = AudioOwnDspBufferLength;
        Expect(own.Initialize(config, CreatePhantomAudioBackend, CreatePhantomAudioClipBackend), "start with the output's own buffer");
        Require(own.DspBufferLength() == own.DspBufferLengths().own && own.DspBufferLength() > 0,
                "Started without a length, the output's own buffer must play.");

        Rig fmod;
        Start(fmod, false, AudioOutputBackend::NoSound, 8);
        const AudioBufferLengths any = fmod.audio.DspBufferLengths();
        Require(!fmod.audio.ChangesDspBufferWhilePlaying() && any.own == 0, "FMOD starts its mixer anew and has no buffer length of its own.");
        Require(any.Opens(32) && any.Opens(1024), "FMOD takes the length it is asked for.");
        Load(fmod, wave.path, AudioLoadMode::Sample);
        Require(fmod.audio.SetDspBufferSize(Block * 2, 4).has_value() && fmod.audio.DspBufferLength() == Block,
                "FMOD must refuse another buffer while a clip lives.");
        AudioSystem refused;
        Require(refused.Initialize(config, CreateFmodAudioBackend, CreateFmodAudioClipBackend).has_value(),
                "FMOD has no buffer length of its own to start with.");
    }

    // Whether the sound is moved back to its time on a device whose clock is far off: PhantomAudio's to choose at any
    // time, with sounds playing, and kept across outputs. FMOD has no such thing and says so.
    void ClockCorrectionIsAChoice()
    {
        {
            AudioSystem stopped;
            Require(!stopped.SupportsClockCorrection() && stopped.SetClockCorrection(true).has_value(),
                    "A system that was not initialized corrects nothing.");
        }
        for (const bool mixer : {false, true})
        {
            Rig rig;
            Start(rig, mixer, AudioOutputBackend::NoSound, 8);
            auto bus = rig.audio.CreateBus("Held", nullptr);
            Require(std::holds_alternative<std::unique_ptr<AudioBus>>(bus), "A bus must be made.");
            Require(!rig.audio.ClockCorrection(), "The correction is off until the program asks for it.");
            Require(rig.audio.SupportsClockCorrection() == mixer, "Only PhantomAudio corrects a device's clock.");
            const std::optional<std::string> refused = rig.audio.SetClockCorrection(true);
            Require(refused.has_value() != mixer && rig.audio.ClockCorrection() == mixer, "It is turned on, or refused with a reason.");
            Require(!refused || refused->find("FMOD") != std::string::npos, "The reason must name who refuses.");
            Expect(rig.audio.SetOutputBackend(AudioOutputBackend::Offline), "to Offline");
            Require(rig.audio.ClockCorrection() == mixer, "Another output keeps the choice.");
            Expect(rig.audio.SetClockCorrection(false), "turn it off");
            Require(!rig.audio.ClockCorrection(), "It can be turned off again.");
        }
    }

    // Holding a device alone (WasapiExclusive), as far as it can be seen without a device. No test asks the mixer
    // backend for WasapiExclusive: that would hold this PC's device alone and silence every other program on it. What
    // the library does then is tested in its own repository, on steered devices.
    void HoldingADeviceAloneWithoutADevice()
    {
        const TemporaryWave wave("mixer-hold", 2, 48000, Tone(2, 48000));
        Rig rig;
        Start(rig, true, AudioOutputBackend::NoSound, 8);
        Load(rig, wave.path, AudioLoadMode::Sample);
        Play(rig, AudioPlaybackSettings{});
        Require(rig.audio.ExclusiveOutputHeld(), "A device asked for alone is held from the start.");
        // With another output asked for the hold is only remembered: nothing opens again and the voice plays on.
        Expect(rig.audio.SetExclusiveOutputHeld(false), "let go with NoSound asked for");
        Require(!rig.audio.ExclusiveOutputHeld() && rig.audio.ActiveOutput() == AudioOutputBackend::NoSound && rig.voice->IsPlaying(),
                "Letting go with another output asked for must change nothing that plays.");
        Expect(rig.audio.SetExclusiveOutputHeld(true), "hold again");
        Require(rig.audio.ExclusiveOutputHeld() && rig.voice->IsPlaying(), "The hold must be remembered.");

        // FMOD has no such output: it refuses it by name, as a change and at the start, and has nothing to let go of.
        Rig fmod;
        Start(fmod, false, AudioOutputBackend::NoSound, 8);
        const std::optional<std::string> refused = fmod.audio.SetOutputBackend(AudioOutputBackend::WasapiExclusive);
        Require(refused && refused->find("exclusive") != std::string::npos, "FMOD must refuse WASAPI exclusive by name.");
        Require(fmod.audio.ActiveOutput() == AudioOutputBackend::NoSound && fmod.audio.RequestedOutput() == AudioOutputBackend::NoSound,
                "The refused output must leave FMOD's as it was.");
        Expect(fmod.audio.SetExclusiveOutputHeld(false), "let go on FMOD");
        Require(fmod.audio.ExclusiveOutputHeld(), "FMOD holds no device alone, so there is nothing it lets go of.");
        // At the start the engine goes on to the next output it may fall back to. WASAPI is left out here: it would
        // open this PC's device.
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::WasapiExclusive;
        config.fallBackToWasapi = false;
        AudioSystem started;
        Expect(started.Initialize(config, CreateFmodAudioBackend, CreateFmodAudioClipBackend), "start FMOD asked for WASAPI exclusive");
        Require(started.ActiveOutput() == AudioOutputBackend::NoSound, "FMOD asked for WASAPI exclusive must fall back.");
        config.allowNoSoundFallback = false;
        AudioSystem unstarted;
        const std::optional<std::string> why = unstarted.Initialize(config, CreateFmodAudioBackend, CreateFmodAudioClipBackend);
        Require(why && why->find("exclusive") != std::string::npos && !unstarted.IsInitialized(),
                "Without a fallback FMOD asked for WASAPI exclusive must not start, and say why.");
        Require(unstarted.ExclusiveOutputHeld() && unstarted.SetExclusiveOutputHeld(false).has_value(),
                "An audio system that did not start refuses the change with a reason.");
    }
}

int TestMixerBackend(const char* const dumpFolder)
{
    try
    {
        ScheduledStartIsExact();
        LimitsAndLifetimes();
        LoadingAndStretch();
        NoSoundKeepsThePace();
        TheEstimatedClockBeginsAnewWithTheStream();
        TheBufferChangesUnderWhatPlays();
        HoldingADeviceAloneWithoutADevice();
        ClockCorrectionIsAChoice();
        StreamRestartAlwaysSounds();
        OutputChangeKeepsTheTimeline(false);
        OutputChangeKeepsTheTimeline(true);
        CompareWithFmod(dumpFolder);
        std::cout << "Mixer backend passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Mixer backend failed: " << error.what() << '\n';
        return 1;
    }
}

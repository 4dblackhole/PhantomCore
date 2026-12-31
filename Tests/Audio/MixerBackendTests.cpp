#include "MixerBackendTests.h"

#include "AudioBackends.h"
#include "TemporaryWave.h"

#include "PhantomCore.h"

#include <algorithm>
#include <array>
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
    // Frames after a change that are compared apart: a ramp or a filter's edge is there.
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

    void Start(Rig& rig, const TestedBackend& backend, const AudioOutputBackend output, const int voices)
    {
        AudioConfig config;
        config.preferredBackend = output;
        config.dspBufferLength = Block;
        config.maxVirtualChannels = voices;
        config.mixObserver = &rig.record;
        if (const auto failed = rig.audio.Initialize(config, backend.system, backend.clip))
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

    // A cosine on every channel, a fifth apart, so a sound's first sample is its loudest and channels differ. `place` is
    // a frame of the file, or a place between two.
    [[nodiscard]] double ToneAt(const std::uint16_t channel, const std::uint32_t rate, const double place)
    {
        const double hertz = 1000.0 * std::pow(1.5, channel);
        return std::cos(2.0 * std::numbers::pi * hertz * place / rate) * Amplitude;
    }

    [[nodiscard]] std::vector<std::int16_t> Tone(const std::uint16_t channels, const std::uint32_t rate)
    {
        std::vector<std::int16_t> samples(static_cast<std::size_t>(rate) * channels);
        for (std::size_t frame = 0; frame < rate; ++frame)
        {
            for (std::uint16_t channel = 0; channel < channels; ++channel)
                samples[frame * channels + channel] =
                    static_cast<std::int16_t>(std::lround(ToneAt(channel, rate, static_cast<double>(frame)) * 32767.0));
        }
        return samples;
    }

    // The file's own samples, but for their rounding (of six channels together).
    constexpr double SameSamples = -84.0;

    // A stretch of the script in which the file is heard: from which place, how fast, and how loud. A
    // change of loudness reaches `last` with the stretch's last frame, in equal steps.
    struct Heard
    {
        std::uint64_t from{}, to{};
        double place{};
        double speed{1.0};
        double first{1.0}, last{1.0};
    };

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
        // What must be heard. Stretches that overlap sound together.
        std::vector<Heard> wanted;
        // The most the mix may be off near the changes, in dBFS. Away from them it is SameSamples.
        double changingLimit{SameSamples};
    };
    // Where a resampled sound begins, the filter reaches into the silence before it: at the file's own speed, and at 1.5
    // times it.
    constexpr double ResampledEdge = -35.0, FasterEdge = -20.0;
    constexpr std::uint32_t ScenarioBlocks = 60;
    constexpr std::uint64_t ScenarioFrames = static_cast<std::uint64_t>(ScenarioBlocks) * Block;
    // Every change of loudness takes this long.
    constexpr std::uint64_t RampFrames = 64;

    [[nodiscard]] AudioPlaybackSettings At(const Rig& rig, const std::uint64_t time)
    {
        AudioPlaybackSettings settings;
        settings.startDspClock = rig.origin + time;
        return settings;
    }

    // The stereo frames the script made, from its time 0.
    [[nodiscard]] std::vector<float> Run(const Scenario& scenario, const TestedBackend& backend)
    {
        const TemporaryWave wave(std::string("script-") + backend.name, scenario.channels, scenario.rate,
                                 Tone(scenario.channels, scenario.rate));
        Rig rig;
        Start(rig, backend, AudioOutputBackend::Offline, 64);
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

    // How much of each of the file's channels the left and the right speaker play: mono 3 dB down on both; of 5.1 the
    // centre and the side's surround 3 dB down on top of the front, and no low-frequency channel.
    constexpr double Half = std::numbers::sqrt2 / 2.0;
    using Speakers = std::array<double, 2>;
    [[nodiscard]] std::span<const Speakers> SpeakersOf(const std::uint16_t channels)
    {
        static constexpr std::array<Speakers, 1> Mono{{{Half, Half}}};
        static constexpr std::array<Speakers, 2> Stereo{{{1.0, 0.0}, {0.0, 1.0}}};
        static constexpr std::array<Speakers, 6> Surround{{{1.0, 0.0}, {0.0, 1.0}, {Half, Half}, {0.0, 0.0}, {Half, 0.0}, {0.0, Half}}};
        if (channels == 1)
            return Mono;
        return channels == 2 ? std::span<const Speakers>(Stereo) : std::span<const Speakers>(Surround);
    }

    // The mix a script must give, stereo.
    [[nodiscard]] std::vector<float> Wanted(const Scenario& scenario)
    {
        std::vector<double> mix(static_cast<std::size_t>(ScenarioFrames) * 2);
        const std::span<const Speakers> speakers = SpeakersOf(scenario.channels);
        for (const Heard& heard : scenario.wanted)
        {
            const double length = static_cast<double>(heard.to - heard.from);
            for (std::uint64_t frame = heard.from; frame < heard.to; ++frame)
            {
                const double into = static_cast<double>(frame - heard.from);
                const double gain = heard.first + (heard.last - heard.first) * (into + 1.0) / length;
                for (std::uint16_t channel = 0; channel < scenario.channels; ++channel)
                {
                    const double value = gain * ToneAt(channel, scenario.rate, heard.place + into * heard.speed);
                    mix[frame * 2] += value * speakers[channel][0];
                    mix[frame * 2 + 1] += value * speakers[channel][1];
                }
            }
        }
        std::vector<float> wanted(mix.size());
        std::ranges::transform(mix, wanted.begin(), [](const double value) { return static_cast<float>(value); });
        return wanted;
    }

    struct Difference
    {
        long long wantedOnset{}, onset{};
        // The largest difference away from the changes, and near them.
        float steady{}, changing{};
    };

    [[nodiscard]] Difference Compare(const Scenario& scenario, const std::vector<float>& wanted,
                                     const std::vector<float>& made)
    {
        Difference difference{Onset(wanted), Onset(made)};
        for (std::size_t frame = 0; frame < wanted.size() / 2; ++frame)
        {
            const float left = std::abs(wanted[frame * 2] - made[frame * 2]);
            const float right = std::abs(wanted[frame * 2 + 1] - made[frame * 2 + 1]);
            const float off = std::max(left, right);
            const bool nearChange = std::ranges::any_of(scenario.changes, [frame](const std::uint64_t change)
            {
                return frame + 16 >= change && frame < change + TransitionFrames;
            });
            float& most = nearChange ? difference.changing : difference.steady;
            most = std::max(most, off);
        }
        return difference;
    }

    // The place of a sound started at 1000, and a change of its loudness, at a script time.
    [[nodiscard]] constexpr double After(const std::uint64_t time) { return static_cast<double>(time - 1000); }
    [[nodiscard]] constexpr Heard Ramp(const std::uint64_t time, const double from, const double to)
    {
        return {time, time + RampFrames, After(time), 1.0, from, to};
    }

    [[nodiscard]] std::vector<Scenario> Scenarios()
    {
        const auto scheduled = [](Rig& rig, const std::uint32_t block)
        {
            if (block == 0)
                Play(rig, At(rig, 1000));
        };
        const std::vector<Heard> whole{{1000, ScenarioFrames}};
        std::vector<Scenario> scenarios;
        scenarios.push_back({"scheduled start, stereo 48000", 2, 48000, AudioLoadMode::Sample, scheduled, {1000},
                             whole});
        scenarios.push_back({"scheduled start, mono 48000", 1, 48000, AudioLoadMode::Sample, scheduled, {1000},
                             whole});
        scenarios.push_back({"scheduled start, six channels", 6, 48000, AudioLoadMode::Sample, scheduled, {1000},
                             whole});
        scenarios.push_back({"resampled from 44100", 2, 44100, AudioLoadMode::Sample, scheduled, {1000},
                             {{1000, ScenarioFrames, 0.0, 44100.0 / 48000.0}}});
        scenarios.back().changingLimit = ResampledEdge;
        scenarios.push_back({"stream, scheduled start", 2, 48000, AudioLoadMode::Stream, scheduled, {1000},
                             whole});
        scenarios.push_back({"start at once", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block == 2)
                                     Play(rig, AudioPlaybackSettings{});
                             },
                             {2 * Block},
                             {{2 * Block, ScenarioFrames}}});
        scenarios.push_back({"start position 250 ms", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block != 0)
                                     return;
                                 AudioPlaybackSettings settings = At(rig, 1000);
                                 settings.startPositionMicroseconds = 250'000;
                                 Play(rig, settings);
                             },
                             {1000},
                             {{1000, ScenarioFrames, 12000.0}}});
        scenarios.push_back({"end clock", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block != 0)
                                     return;
                                 AudioPlaybackSettings settings = At(rig, 1000);
                                 settings.endDspClock = rig.origin + 5000;
                                 Play(rig, settings);
                             },
                             {1000, 5000},
                             {{1000, 5000}}});
        scenarios.push_back({"pitch 1.5", 2, 48000, AudioLoadMode::Sample,
                             [](Rig& rig, const std::uint32_t block)
                             {
                                 if (block != 0)
                                     return;
                                 AudioPlaybackSettings settings = At(rig, 1000);
                                 settings.pitch = 1.5F;
                                 Play(rig, settings);
                             },
                             {1000},
                             {{1000, ScenarioFrames, 0.0, 1.5}}});
        scenarios.back().changingLimit = FasterEdge;
        scenarios.push_back({"volume change", 2, 48000, AudioLoadMode::Sample,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block == 20)
                                     Expect(rig.voice->SetVolume(0.25F), "volume");
                             },
                             {1000, 20 * Block},
                             {{1000, 20 * Block}, Ramp(20 * Block, 1.0, 0.25), {20 * Block + RampFrames, ScenarioFrames, After(20 * Block + RampFrames), 1.0, 0.25, 0.25}}});
        scenarios.push_back({"pause and resume", 2, 48000, AudioLoadMode::Sample,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block == 20)
                                     Expect(rig.voice->SetPaused(true), "pause");
                                 if (block == 30)
                                     Expect(rig.voice->SetPaused(false), "resume");
                             },
                             {1000, 20 * Block, 30 * Block},
                             {{1000, 20 * Block}, Ramp(20 * Block, 1.0, 0.0), {30 * Block, 30 * Block + RampFrames, After(20 * Block), 1.0, 0.0, 1.0}, {30 * Block + RampFrames, ScenarioFrames, After(20 * Block + RampFrames)}}});
        scenarios.push_back({"stop", 2, 48000, AudioLoadMode::Sample,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block == 20)
                                     Expect(rig.voice->Stop(), "stop");
                             },
                             {1000, 20 * Block},
                             {{1000, 20 * Block}, Ramp(20 * Block, 1.0, 0.0)}});
        scenarios.push_back({"sample restart (tail goes on)", 2, 48000, AudioLoadMode::Sample,
                             [scheduled](Rig& rig, const std::uint32_t block)
                             {
                                 scheduled(rig, block);
                                 if (block == 20)
                                     Expect(rig.voice->Restart(At(rig, 21 * Block), nullptr), "restart");
                             },
                             {1000, 21 * Block},
                             {{1000, ScenarioFrames}, {21 * Block, ScenarioFrames}}});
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
                             {1000, 20 * Block},
                             {{1000, 20 * Block}, {20 * Block, ScenarioFrames, 24000.0}}});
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
                             {1000, 20 * Block, 30 * Block, 40 * Block},
                             {{1000, 20 * Block}, Ramp(20 * Block, 1.0, 0.5), {20 * Block + RampFrames, 30 * Block, After(20 * Block + RampFrames), 1.0, 0.5, 0.5}, Ramp(30 * Block, 0.5, 0.0), Ramp(40 * Block, 0.0, 0.5), {40 * Block + RampFrames, ScenarioFrames, After(40 * Block + RampFrames), 1.0, 0.5, 0.5}}});
        return scenarios;
    }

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

    // Runs every script and holds its mix against the one computed from the file (Wanted), and prints how far they are
    // apart. The rules it is computed by are the mixer's own (PhantomAudio's Docs/Mixer.md). They were checked against a
    // second mixer while the engine still had one: on 2026-12-30 (engine f1b7887) FMOD 2.03.15 gave the same mix for the
    // same scripts. Every sound began on its frame, and away from the changes the two were within -84 dBFS of the
    // computed one, FMOD's resampler (linear) within -50. Only FMOD's fades of a pause, a stop and a start at a position
    // ran later than the mixer's.
    void EveryScriptGivesItsMix(const char* const dumpFolder)
    {
        std::cout << std::fixed << std::setprecision(1);
        for (const Scenario& scenario : Scenarios())
        {
            const std::vector<float> wanted = Wanted(scenario);
            Dump(dumpFolder, "wanted", scenario, wanted);
            for (const TestedBackend& backend : TestedBackends)
            {
                const std::vector<float> made = Run(scenario, backend);
                Dump(dumpFolder, backend.name, scenario, made);
                const Difference difference = Compare(scenario, wanted, made);
                std::cout << "script | " << scenario.name << " | " << backend.name << " | onset " << difference.onset << " for "
                          << difference.wantedOnset << " | steady " << Decibels(difference.steady) << " dBFS | near changes "
                          << Decibels(difference.changing) << " dBFS\n";
                const std::string name = std::string(backend.name) + ", " + scenario.name;
                Require(difference.onset == difference.wantedOnset, name + ": the sound must start on its frame.");
                Require(Decibels(difference.steady) <= SameSamples, name + ": the mix must be the computed one.");
                Require(Decibels(difference.changing) <= scenario.changingLimit, name + ": the mix must be the computed one near the changes.");
            }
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
                                {1000},
                                {}};
        const std::vector<float> made = Run(scenario, PhantomAudioTestedBackend);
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
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::Offline, Voices);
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
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::Offline, 64);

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
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::NoSound, 64);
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
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::NoSound, 8);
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
    // It tells the output's own length and the lengths that open as asked for.
    void TheBufferChangesUnderWhatPlays()
    {
        const TemporaryWave wave("mixer-buffer", 2, 48000, Tone(2, 48000));
        Rig rig;
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::NoSound, 8);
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
    }

    // Whether the sound is moved back to its time on a device whose clock is far off: the program's to choose at
    // any time, with sounds playing, and kept across outputs.
    void ClockCorrectionIsAChoice()
    {
        {
            AudioSystem stopped;
            Require(!stopped.SupportsClockCorrection() && stopped.SetClockCorrection(true).has_value(),
                    "A system that was not initialized corrects nothing.");
        }
        Rig rig;
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::NoSound, 8);
        auto bus = rig.audio.CreateBus("Held", nullptr);
        Require(std::holds_alternative<std::unique_ptr<AudioBus>>(bus), "A bus must be made.");
        Require(rig.audio.SupportsClockCorrection() && !rig.audio.ClockCorrection(), "The correction is off until the program asks for it.");
        Expect(rig.audio.SetClockCorrection(true), "turn it on");
        Require(rig.audio.ClockCorrection(), "It is turned on.");
        Expect(rig.audio.SetOutputBackend(AudioOutputBackend::Offline), "to Offline");
        Require(rig.audio.ClockCorrection(), "Another output keeps the choice.");
        Expect(rig.audio.SetClockCorrection(false), "turn it off");
        Require(!rig.audio.ClockCorrection(), "It can be turned off again.");
    }

    // Holding a device alone (WasapiExclusive), as far as it can be seen without a device. No test asks the mixer
    // backend for WasapiExclusive: that would hold this PC's device alone and silence every other program on it. What
    // the library does then is tested in its own repository, on steered devices.
    void HoldingADeviceAloneWithoutADevice()
    {
        const TemporaryWave wave("mixer-hold", 2, 48000, Tone(2, 48000));
        Rig rig;
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::NoSound, 8);
        Load(rig, wave.path, AudioLoadMode::Sample);
        Play(rig, AudioPlaybackSettings{});
        Require(rig.audio.ExclusiveOutputHeld(), "A device asked for alone is held from the start.");
        // With another output asked for the hold is only remembered: nothing opens again and the voice plays on.
        Expect(rig.audio.SetExclusiveOutputHeld(false), "let go with NoSound asked for");
        Require(!rig.audio.ExclusiveOutputHeld() && rig.audio.ActiveOutput() == AudioOutputBackend::NoSound && rig.voice->IsPlaying(),
                "Letting go with another output asked for must change nothing that plays.");
        Expect(rig.audio.SetExclusiveOutputHeld(true), "hold again");
        Require(rig.audio.ExclusiveOutputHeld() && rig.voice->IsPlaying(), "The hold must be remembered.");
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
        EveryScriptGivesItsMix(dumpFolder);
        std::cout << "Mixer backend passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Mixer backend failed: " << error.what() << '\n';
        return 1;
    }
}

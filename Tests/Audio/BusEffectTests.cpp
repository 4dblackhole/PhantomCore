#include "BusEffectTests.h"

#include "AudioResults.h"
#include "TemporaryWave.h"

#include "PhantomCore.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr int Rate = 48000;
    constexpr std::uint32_t Block = 256;
    // What every sound is made of: one tone the filters below leave alone, one near their cutoff, one they take away.
    constexpr std::array Tones{400.0, 4000.0, 12000.0};
    constexpr double ToneAmplitude = 0.15;
    // Longer than any one test plays it.
    constexpr double SoundSeconds = 10.0;
    // Measured over a quarter second, in which every tone has whole periods; before that the effect settles.
    constexpr std::uint32_t MeasuredFrames = Rate / 4;
    constexpr std::uint32_t SettleBlocks = Rate / Block;
    // Quieter than this is measured as this.
    constexpr double SilenceDecibels = -90.0;
    // Two measurements of the same setting.
    constexpr double SameSetting = 0.05;
    // The two backends' filters with one setting, where either leaves something to hear.
    constexpr double SameFilter = 1.5;
    constexpr double Heard = -40.0;

    constexpr float FirstCutoffHz = 5000.0F, FirstWetDecibels = -6.0F;
    constexpr float LowestCutoffHz = 10.0F, HighestCutoffHz = 22000.0F;
    constexpr float LowestWetDecibels = -80.0F, HighestWetDecibels = 20.0F;

    void Require(const bool condition, const std::string& message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    void Expect(const std::optional<std::string>& failed, const std::string& what)
    {
        Require(!failed, what + ": " + failed.value_or(""));
    }

    struct Backend
    {
        const char* name;
        AudioBackendFactory output;
        AudioClipBackendFactory clips;
        bool hasEveryEffect;
    };
    const std::array Backends{
        Backend{"FMOD", CreateFmodAudioBackend, CreateFmodAudioClipBackend, true},
        Backend{"PhantomAudio", CreatePhantomAudioBackend, CreatePhantomAudioClipBackend, false},
    };

    class MixRecord final : public IAudioMixObserver
    {
    public:
        void OnMixed(const std::span<const float> samples, const std::uint32_t channels) noexcept override
        {
            for (std::size_t at = 0; at < samples.size(); at += channels)
                left.push_back(samples[at]);
        }
        std::vector<float> left;
    };

    // Declared so that the effect, voice, bus and clip go before the audio system, and the record after it.
    struct Rig
    {
        MixRecord record;
        AudioSystem audio;
        std::unique_ptr<AudioClip> clip;
        std::unique_ptr<AudioBus> bus;
        std::unique_ptr<AudioVoice> voice;
        std::unique_ptr<AudioEffect> effect;

        void Mix(const std::uint32_t blocks)
        {
            for (std::uint32_t block = 0; block < blocks; ++block)
                audio.Update();
        }
    };

    // The same on both channels: a mono sound would be 3 dB quieter on each speaker.
    [[nodiscard]] std::vector<std::int16_t> ThreeTones()
    {
        const auto frames = static_cast<std::size_t>(SoundSeconds * Rate);
        std::vector<std::int16_t> samples(frames * 2);
        for (std::size_t frame = 0; frame < frames; ++frame)
        {
            double value = 0.0;
            for (const double hertz : Tones)
                value += std::sin(2.0 * std::numbers::pi * hertz * static_cast<double>(frame) / Rate);
            samples[frame * 2] = samples[frame * 2 + 1] = static_cast<std::int16_t>(value * ToneAmplitude * 32767.0);
        }
        return samples;
    }

    [[nodiscard]] std::unique_ptr<AudioEffect> Add(AudioBus& bus, const AudioEffectType type)
    {
        std::string error;
        auto effect = Made(bus.AddEffect(type), error);
        Require(effect != nullptr, "An effect must be made: " + error);
        return effect;
    }

    // A sound that plays on a bus of its own.
    void Start(Rig& rig, const Backend& backend, const TemporaryWave& wave)
    {
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::Offline;
        config.sampleRate = Rate;
        config.dspBufferLength = Block;
        config.mixObserver = &rig.record;
        Expect(rig.audio.Initialize(config, backend.output, backend.clips), "The audio system must start");
        std::string error;
        rig.clip = Made(rig.audio.LoadSound(wave.path, AudioLoadMode::Sample), error);
        Require(rig.clip != nullptr, "The sound must load: " + error);
        rig.bus = Made(rig.audio.CreateBus("effects", nullptr), error);
        Require(rig.bus != nullptr, "A bus must be made: " + error);
        rig.voice = Made(rig.clip->Play(AudioPlaybackSettings{}, rig.bus.get()), error);
        Require(rig.voice != nullptr, "The sound must play: " + error);
    }

    // How loud each tone is, against how loud it is in the file.
    using Levels = std::array<double, Tones.size()>;

    [[nodiscard]] Levels Measure(const std::span<const float> samples)
    {
        Levels levels{};
        for (std::size_t tone = 0; tone < Tones.size(); ++tone)
        {
            double real = 0.0, imaginary = 0.0;
            for (std::size_t frame = 0; frame < samples.size(); ++frame)
            {
                const double angle = 2.0 * std::numbers::pi * Tones[tone] * static_cast<double>(frame) / Rate;
                real += samples[frame] * std::cos(angle);
                imaginary += samples[frame] * std::sin(angle);
            }
            const double amplitude = 2.0 * std::hypot(real, imaginary) / static_cast<double>(samples.size());
            levels[tone] = amplitude > 0.0 ? std::max(20.0 * std::log10(amplitude / ToneAmplitude), SilenceDecibels) : SilenceDecibels;
        }
        return levels;
    }

    // What is heard once the last change has settled.
    [[nodiscard]] Levels Settled(Rig& rig)
    {
        rig.Mix(SettleBlocks);
        const std::size_t from = rig.record.left.size();
        rig.Mix(MeasuredFrames / Block + 1);
        return Measure(std::span<const float>(rig.record.left).subspan(from, MeasuredFrames));
    }

    [[nodiscard]] double Apart(const Levels& a, const Levels& b)
    {
        double most = 0.0;
        for (std::size_t tone = 0; tone < a.size(); ++tone)
            most = std::max(most, std::abs(a[tone] - b[tone]));
        return most;
    }

    [[nodiscard]] std::string Text(const Levels& levels)
    {
        std::string text;
        for (const double level : levels)
            text += std::to_string(level) + " dB ";
        return text;
    }

    void RequireSame(const Levels& a, const Levels& b, const std::string& what)
    {
        Require(Apart(a, b) <= SameSetting, what + ": " + Text(a) + "against " + Text(b));
    }

    struct Setting
    {
        AudioEffectType type;
        AudioEffectParameter parameter;
        std::optional<float> value; // empty: as the effect was made
    };

    [[nodiscard]] Levels Hear(const Backend& backend, const TemporaryWave& wave, const std::optional<Setting>& setting)
    {
        Rig rig;
        Start(rig, backend, wave);
        if (setting)
        {
            rig.effect = Add(*rig.bus, setting->type);
            Require(rig.effect->Type() == setting->type, "An effect must know its type.");
            if (setting->value)
                Expect(rig.effect->SetParameter(setting->parameter, *setting->value), "A parameter of the effect must be taken");
        }
        return Settled(rig);
    }

    struct Bounds
    {
        const char* name;
        AudioEffectType type;
        AudioEffectParameter parameter;
        float first, lowest, highest;
        // Outside the range on each side.
        float below, above;
        // The end of the range at which the effect changes nothing.
        float unheard;
    };
    constexpr std::array Effects{
        Bounds{"low pass", AudioEffectType::LowPass, AudioEffectParameter::CutoffHz, FirstCutoffHz, LowestCutoffHz,
               HighestCutoffHz, 1.0F, 1.0e6F, HighestCutoffHz},
        Bounds{"high pass", AudioEffectType::HighPass, AudioEffectParameter::CutoffHz, FirstCutoffHz, LowestCutoffHz,
               HighestCutoffHz, 1.0F, 1.0e6F, LowestCutoffHz},
        Bounds{"reverb", AudioEffectType::Reverb, AudioEffectParameter::WetLevelDb, FirstWetDecibels, LowestWetDecibels,
               HighestWetDecibels, -500.0F, 100.0F, LowestWetDecibels},
    };

    void ValuesAreTheContracts(const Backend& backend, const TemporaryWave& wave)
    {
        const Levels dry = Hear(backend, wave, std::nullopt);
        Require(Apart(dry, Levels{}) <= SameSetting, "The sound without an effect must be the file's: " + Text(dry));
        for (const Bounds& effect : Effects)
        {
            const std::string what = std::string(backend.name) + " " + effect.name;
            const auto heard = [&](const std::optional<float> value) {
                return Hear(backend, wave, Setting{effect.type, effect.parameter, value});
            };
            const Levels first = heard(std::nullopt);
            RequireSame(first, heard(effect.first), what + ", as made and set to its first value");
            RequireSame(heard(effect.below), heard(effect.lowest), what + ", below the range and at its lowest");
            RequireSame(heard(effect.above), heard(effect.highest), what + ", above the range and at its highest");
            Require(Apart(first, dry) > 1.0, what + " must be heard as made: " + Text(first));
            // The low pass at the top of its range still leans on the highest tone a little.
            constexpr double Unheard = 0.6;
            const Levels open = heard(effect.unheard);
            Require(Apart(open, dry) < Unheard, what + " must change nothing at that end of its range: " + Text(open));
        }
    }

    void BypassLeavesTheSoundAlone(const Backend& backend, const TemporaryWave& wave)
    {
        for (const Bounds& effect : Effects)
        {
            const std::string what = std::string(backend.name) + " " + effect.name;
            Rig rig;
            Start(rig, backend, wave);
            const Levels dry = Settled(rig);
            rig.effect = Add(*rig.bus, effect.type);
            Expect(rig.effect->SetBypass(true), what + ", bypass");
            RequireSame(Settled(rig), dry, what + ", bypassed right after it was made, and without it");
            // The way automation starts an effect that was made ahead of time.
            Expect(rig.effect->SetBypass(false), what + ", bypass off");
            Expect(rig.effect->SetParameter(effect.parameter, effect.first), what + ", a value");
            const Levels on = Settled(rig);
            Require(Apart(on, dry) > 1.0, what + " must be heard again: " + Text(on));
            Expect(rig.effect->SetBypass(true), what + ", bypass again");
            RequireSame(Settled(rig), dry, what + ", bypassed again, and without it");
            rig.effect.reset();
            RequireSame(Settled(rig), dry, what + ", destroyed, and without it");
        }
    }

    void RefusesWhatAnEffectDoesNotHave(const Backend& backend, const TemporaryWave& wave)
    {
        Rig rig;
        Start(rig, backend, wave);
        for (const Bounds& effect : Effects)
        {
            const auto made = Add(*rig.bus, effect.type);
            Require(made->SetParameter(AudioEffectParameter::Ratio, 2.0F).has_value(), "A parameter of another effect must be refused.");
        }
        for (const AudioEffectType type : {AudioEffectType::Compressor, AudioEffectType::Delay})
        {
            std::string error;
            const auto made = Made(rig.bus->AddEffect(type), error);
            Require((made != nullptr) == backend.hasEveryEffect, std::string(backend.name) + ": the compressor and the delay.");
            Require(made != nullptr || !error.empty(), "What is refused must have a reason.");
        }
    }

    [[nodiscard]] float Peak(const std::span<const float> samples)
    {
        float peak = 0.0F;
        for (const float sample : samples)
            peak = std::max(peak, std::abs(sample));
        return peak;
    }

    // The effects hear what the bus plays after its volume: a room rings on when its bus goes silent.
    void TheRoomRingsOnBehindAMutedBus(const Backend& backend, const TemporaryWave& wave)
    {
        constexpr std::uint32_t TailBlocks = Rate / 5 / Block;
        constexpr float Audible = 0.001F;
        const auto afterMute = [&](const bool reverb) {
            Rig rig;
            Start(rig, backend, wave);
            if (reverb)
            {
                rig.effect = Add(*rig.bus, AudioEffectType::Reverb);
                Expect(rig.effect->SetParameter(AudioEffectParameter::WetLevelDb, 0.0F), "a wet level");
            }
            rig.Mix(SettleBlocks);
            Expect(rig.bus->SetMuted(true), "mute");
            rig.Mix(8);
            const std::size_t from = rig.record.left.size();
            rig.Mix(TailBlocks);
            return Peak(std::span<const float>(rig.record.left).subspan(from));
        };
        Require(afterMute(false) < Audible, std::string(backend.name) + ": a muted bus must be silent.");
        Require(afterMute(true) > Audible, std::string(backend.name) + ": the room must ring on when its bus is muted.");
    }

    // The Client lets go of an effect before its bus; the other order, and an effect that outlives the audio system,
    // must do no harm.
    void AnyOrderOfEndingIsSafe(const Backend& backend, const TemporaryWave& wave)
    {
        const std::string name = backend.name;
        {
            Rig rig;
            Start(rig, backend, wave);
            rig.effect = Add(*rig.bus, AudioEffectType::LowPass);
            rig.Mix(4);
            rig.bus.reset();
            rig.Mix(4);
            static_cast<void>(rig.effect->SetParameter(AudioEffectParameter::CutoffHz, LowestCutoffHz));
            static_cast<void>(rig.effect->SetBypass(true));
            Require(rig.voice->IsPlaying(), name + ": the voice must outlive its bus.");
            RequireSame(Settled(rig), Levels{}, name + ": a sound whose bus is gone and whose effect is bypassed");
            rig.effect.reset();
            RequireSame(Settled(rig), Levels{}, name + ": a sound whose bus and effect are gone");
        }
        Rig rig;
        Start(rig, backend, wave);
        rig.effect = Add(*rig.bus, AudioEffectType::Reverb);
        rig.audio.Shutdown();
        Require(rig.effect->SetParameter(AudioEffectParameter::WetLevelDb, 0.0F).has_value() && rig.effect->SetBypass(true).has_value(),
                name + ": an effect must be refused after the audio system ended.");
        std::string error;
        Require(Made(rig.bus->AddEffect(AudioEffectType::Reverb), error) == nullptr && !error.empty(),
                name + ": and so must a new one.");
    }

    // Quickly made, changed and let go while the bus plays; then as many at once as a chart could ever ask for.
    void ManyEffectsComeAndGo(const Backend& backend, const TemporaryWave& wave)
    {
        constexpr int Rounds = 2000;
        constexpr std::size_t AtOnce = 64;
        Rig rig;
        Start(rig, backend, wave);
        for (int round = 0; round < Rounds; ++round)
        {
            const Bounds& effect = Effects[static_cast<std::size_t>(round) % Effects.size()];
            rig.effect = Add(*rig.bus, effect.type);
            Expect(rig.effect->SetParameter(effect.parameter, round % 2 == 0 ? effect.lowest : effect.highest), "a value");
            Expect(rig.effect->SetBypass(round % 3 == 0), "a bypass");
            if (round % 8 == 0)
                rig.audio.Update();
        }
        rig.effect.reset();
        for (int time = 0; time < 2; ++time)
        {
            std::vector<std::unique_ptr<AudioEffect>> all;
            rig.Mix(2);
            for (std::size_t index = 0; index < AtOnce; ++index)
                all.push_back(Add(*rig.bus, Effects[index % 2].type));
            rig.Mix(2);
        }
        // A voice that ended would be silent and pass for nothing; the sound must be the file's again.
        std::string error;
        rig.voice = Made(rig.clip->Play(AudioPlaybackSettings{}, rig.bus.get()), error);
        Require(rig.voice != nullptr, "The sound must play again: " + error);
        RequireSame(Settled(rig), Levels{}, std::string(backend.name) + ": the sound after every effect is gone");
    }

    // The same settings through both: the filters must be the same to the ear.
    void TheFiltersAgree(const TemporaryWave& wave)
    {
        constexpr std::array Cutoffs{300.0F, 1000.0F, 3000.0F, 8000.0F, 16000.0F};
        std::cout << std::fixed << std::setprecision(1);
        for (const Bounds& effect : std::span(Effects).first(2))
        {
            for (const float cutoff : Cutoffs)
            {
                const Setting setting{effect.type, effect.parameter, cutoff};
                const Levels fmod = Hear(Backends[0], wave, setting);
                const Levels own = Hear(Backends[1], wave, setting);
                std::cout << effect.name << ' ' << cutoff << " Hz: FMOD";
                for (const double level : fmod)
                    std::cout << ' ' << level;
                std::cout << ", PhantomAudio";
                for (const double level : own)
                    std::cout << ' ' << level;
                std::cout << " dB\n";
                for (std::size_t tone = 0; tone < Tones.size(); ++tone)
                {
                    const bool heard = std::max(fmod[tone], own[tone]) > Heard;
                    Require(!heard || std::abs(fmod[tone] - own[tone]) <= SameFilter,
                            std::string("The backends' filters must sound alike: ") + effect.name + " " + std::to_string(cutoff));
                }
            }
        }
    }
}

int TestBusEffects()
{
    const TemporaryWave wave("bus-effects", 2, Rate, ThreeTones());
    // Every part runs, so that one run tells all that is wrong.
    int failures = 0;
    const auto run = [&failures](const char* const name, const auto& part) {
        try
        {
            part();
        }
        catch (const std::exception& error)
        {
            ++failures;
            std::cerr << "Bus effects failed (" << name << "): " << error.what() << '\n';
        }
    };
    for (const Backend& backend : Backends)
    {
        run("values", [&] { ValuesAreTheContracts(backend, wave); });
        run("bypass", [&] { BypassLeavesTheSoundAlone(backend, wave); });
        run("refusals", [&] { RefusesWhatAnEffectDoesNotHave(backend, wave); });
        run("tail", [&] { TheRoomRingsOnBehindAMutedBus(backend, wave); });
        run("endings", [&] { AnyOrderOfEndingIsSafe(backend, wave); });
        run("many", [&] { ManyEffectsComeAndGo(backend, wave); });
    }
    run("both alike", [&] { TheFiltersAgree(wave); });
    std::cout << (failures == 0 ? "Bus effects passed.\n" : "Bus effects failed.\n");
    return failures == 0 ? 0 : 1;
}

#include "MixerStreamTests.h"

#include "AudioBackends.h"
#include "AudioResults.h"
#include "LongMp3.h"
#include "PhantomCore.h"

#include <Windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    using Clock = std::chrono::steady_clock;
    // The fixture is a second long, so the file is this many seconds.
    constexpr int SourceSeconds = 120;
    // Short blocks change places often, and most starts are outside them.
    constexpr double BlockSeconds = 6.0;
    constexpr std::uint32_t MixBlock = 256;
    constexpr std::uint32_t MixChannels = 2;
    // A voice that is resumed fades in this long.
    constexpr std::size_t FadeFrames = 64;

    void Require(const bool value, const std::string& message)
    {
        if (!value)
            throw std::runtime_error(message);
    }

    double MillisecondsSince(const Clock::time_point begin)
    {
        return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    }

    struct Source
    {
        std::uint32_t channels{}, rate{};
        std::vector<float> samples;
        [[nodiscard]] std::size_t Frames() const { return samples.size() / channels; }
    };
    Source Decode(const std::filesystem::path& path)
    {
        Source source;
        const auto failed = TryDecodeAudioPcm(path, {}, [&](const std::uint32_t channels, const std::uint32_t rate,
                                                            const std::span<const float> samples) {
            source.channels = channels;
            source.rate = rate;
            source.samples.insert(source.samples.end(), samples.begin(), samples.end());
        });
        Require(!failed, failed.value_or(""));
        Require(source.channels == MixChannels, "The fixture is stereo.");
        return source;
    }

    class MixRecord final : public IAudioMixObserver
    {
    public:
        void OnMixed(const std::span<const float> samples, std::uint32_t) noexcept override
        {
            mixed.insert(mixed.end(), samples.begin(), samples.end());
        }
        std::vector<float> mixed;
    };

    // Declared so that the voice and the clip go before the audio system, and the record after it.
    struct Rig
    {
        MixRecord record;
        AudioSystem audio;
        std::unique_ptr<AudioClip> clip;
        std::unique_ptr<AudioVoice> voice;
    };

    void Start(Rig& rig, const TestedBackend& backend, const AudioOutputBackend output, const std::uint32_t rate,
               const double blockSeconds)
    {
        AudioConfig config;
        config.preferredBackend = output;
        config.sampleRate = static_cast<int>(rate);
        config.dspBufferLength = MixBlock;
        config.streamBlockSeconds = blockSeconds;
        if (output == AudioOutputBackend::Offline)
            config.mixObserver = &rig.record;
        const auto failed = rig.audio.Initialize(config, backend.system, backend.clip);
        Require(!failed, failed.value_or(""));
    }

    void WaitForClip(Rig& rig)
    {
        while (true)
        {
            const AudioClipStatus status = rig.clip->Poll();
            if (const std::string* const reason = std::get_if<std::string>(&status))
                throw std::runtime_error("The clip did not load: " + *reason);
            if (std::get<AudioClipLoadState>(status) != AudioClipLoadState::Loading)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }
    void Load(Rig& rig, const std::filesystem::path& path, const AudioLoadMode mode)
    {
        std::string error;
        rig.clip = Made(rig.audio.LoadSound(path, mode), error);
        Require(rig.clip != nullptr, error);
        WaitForClip(rig);
    }
    // Returns how long the place took. The output goes on meanwhile: the voice is let go in an update.
    double WaitForVoice(Rig& rig)
    {
        const Clock::time_point begin = Clock::now();
        while (true)
        {
            const AudioPreparationStatus status = rig.voice->PreparationState();
            if (const std::string* const reason = std::get_if<std::string>(&status))
                throw std::runtime_error("The voice did not get ready: " + *reason);
            if (std::get<AudioPreparationState>(status) == AudioPreparationState::Ready)
                return MillisecondsSince(begin);
            rig.audio.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }

    AudioPlaybackSettings At(const std::uint64_t frame, const std::uint32_t rate)
    {
        AudioPlaybackSettings settings;
        settings.startPositionMicroseconds = static_cast<std::uint64_t>(
            std::llround(static_cast<double>(frame) * 1'000'000.0 / rate));
        return settings;
    }
    // The frame a position in whole microseconds is.
    std::uint64_t FrameOf(const AudioPlaybackSettings& settings, const std::uint32_t rate)
    {
        return static_cast<std::uint64_t>(
            std::llround(static_cast<long double>(settings.startPositionMicroseconds) * rate / 1'000'000));
    }

    void RequireNoGap(Rig& rig, const std::string& name)
    {
        for (const std::string& record : rig.audio.TakeRecords())
            Require(record.find("ran out") == std::string::npos, name + ": " + record);
    }

    // Mixed as fast as it goes, far faster than the blocks are filled: every sample is still the source's.
    void PlaysTheSource(const std::filesystem::path& path, const Source& source, const float pitch)
    {
        Rig rig;
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::Offline, source.rate, BlockSeconds);
        Load(rig, path, AudioLoadMode::StreamAsyncBuffered);
        const auto duration = rig.clip->GetDurationMicroseconds();
        Require(std::holds_alternative<std::uint64_t>(duration), "A ready clip has a duration.");
        AudioPlaybackSettings settings;
        settings.pitch = pitch;
        settings.startPaused = true;
        std::string error;
        rig.voice = Made(rig.clip->Play(settings, nullptr), error);
        Require(rig.voice != nullptr, error);
        static_cast<void>(WaitForVoice(rig));
        Require(!rig.voice->SetPaused(false), "A paused start is resumed.");
        const std::size_t from = rig.record.mixed.size();
        const Clock::time_point begin = Clock::now();
        while (rig.voice->IsPlaying())
            rig.audio.Update();
        const double took = MillisecondsSince(begin);
        const std::string name = "Pitch " + std::to_string(pitch);
        std::cout << name << ": " << SourceSeconds << " s of source mixed in " << took << " ms\n";
        if (pitch == 1.0F)
        {
            Require(rig.record.mixed.size() - from >= source.samples.size(), "The whole source is mixed.");
            for (std::size_t sample = FadeFrames * MixChannels; sample < source.samples.size(); ++sample)
                Require(rig.record.mixed[from + sample] == source.samples[sample],
                        "Every sample is the source's; not at " + std::to_string(static_cast<double>(sample / 2) / source.rate) + " s");
        }
        rig.voice.reset();
        rig.clip.reset();
        RequireNoGap(rig, name);
    }

    // Starts over from anywhere, again and again: each start gives the source from exactly there.
    void RestartsAnywhere(const std::filesystem::path& path, const Source& source)
    {
        constexpr int Rounds = 300;
        constexpr std::size_t HeardBlocks = 40;
        Rig rig;
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::Offline, source.rate, BlockSeconds);
        Load(rig, path, AudioLoadMode::StreamAsyncBuffered);
        std::mt19937_64 random(5);
        std::string error;
        rig.voice = Made(rig.clip->Play({}, nullptr), error);
        Require(rig.voice != nullptr, error);
        double longest = 0.0;
        std::uint64_t place = 0;
        for (int round = 0; round < Rounds; ++round)
        {
            // Near the place played now, back at the start, or anywhere.
            const std::uint64_t anywhere = random() % (source.Frames() - source.rate);
            const std::uint64_t nearby = std::min<std::uint64_t>(place + random() % source.rate, source.Frames() - source.rate);
            const std::array<std::uint64_t, 3> places{nearby, 0, anywhere};
            AudioPlaybackSettings settings = At(places[static_cast<std::size_t>(round % 3)], source.rate);
            place = FrameOf(settings, source.rate);
            settings.startPaused = true;
            // A second request replaces one that still waits.
            if (round % 5 == 0)
                Require(!rig.voice->Restart(At(anywhere / 2, source.rate), nullptr), "A restart is accepted.");
            Require(!rig.voice->Restart(settings, nullptr), "A restart is accepted.");
            longest = std::max(longest, WaitForVoice(rig));
            Require(!rig.voice->SetPaused(false), "A paused start is resumed.");
            const std::size_t from = rig.record.mixed.size();
            for (std::size_t block = 0; block < HeardBlocks; ++block)
                rig.audio.Update();
            const std::span heard = std::span(rig.record.mixed).subspan(from);
            const std::span expected = std::span(source.samples).subspan(static_cast<std::size_t>(place) * 2, heard.size());
            // A resumed start fades in; past the fade it is the source.
            constexpr std::size_t Fade = FadeFrames * MixChannels;
            Require(std::ranges::equal(heard.subspan(Fade), expected.subspan(Fade)),
                    "Round " + std::to_string(round) + ": what is heard is the source from " +
                        std::to_string(static_cast<double>(place) / source.rate) + " s");
        }
        std::cout << "Restarts: " << Rounds << ", the longest wait " << longest << " ms\n";
        Require(rig.voice->Restart(At(source.Frames(), source.rate), nullptr).has_value(),
                "A start at the end is refused.");
        rig.voice.reset();
        rig.clip.reset();
        RequireNoGap(rig, "Restarts");
    }

    // What is set while a start waits goes with it, and the clip has one voice.
    void WaitsAndGivesWay(const std::filesystem::path& path, const Source& source)
    {
        Rig rig;
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::Offline, source.rate, BlockSeconds);
        Load(rig, path, AudioLoadMode::StreamAsyncBuffered);
        std::string error;
        const AudioPlaybackSettings settings = At(source.rate * std::uint64_t{70}, source.rate);
        rig.voice = Made(rig.clip->Play(settings, nullptr), error);
        Require(rig.voice != nullptr, error);
        Require(rig.voice->PreparationState() == AudioPreparationStatus{AudioPreparationState::Loading},
                "A place outside the blocks is waited for.");
        Require(rig.voice->IsPlaying(), "A voice that waits is not over.");
        rig.audio.Update();
        // Far enough for the place to be there first.
        const std::uint64_t clock = rig.audio.DspClock() + source.rate * std::uint64_t{20};
        Require(!rig.voice->SetVolume(0.5F) && !rig.voice->SetPaused(false) && !rig.voice->SetDelay(clock, std::nullopt),
                "A voice that waits takes changes.");
        static_cast<void>(WaitForVoice(rig));
        Require(rig.audio.DspClock() < clock, "The place is there before the start's clock.");
        const std::uint64_t startsIn = clock - rig.audio.DspClock();
        const std::size_t from = rig.record.mixed.size();
        while (rig.record.mixed.size() < from + (startsIn + 4096) * 2)
            rig.audio.Update();
        const std::size_t first = static_cast<std::size_t>(startsIn) * 2;
        const std::size_t place = static_cast<std::size_t>(FrameOf(settings, source.rate)) * 2;
        bool same = true;
        for (std::size_t sample = 0; sample < 4096 * 2; ++sample)
            same = same && std::abs(rig.record.mixed[from + first + sample] - source.samples[place + sample] * 0.5F) < 1e-6F;
        Require(same, "The start comes at its clock with the volume set while it waited.");

        auto second = Made(rig.clip->Play({}, nullptr), error);
        Require(second != nullptr, error);
        std::swap(rig.voice, second);
        static_cast<void>(WaitForVoice(rig));
        std::swap(rig.voice, second);
        rig.audio.Update();
        Require(!rig.voice->IsPlaying() && second->IsPlaying(), "Another voice of the clip takes over from the first.");
        // The clip goes first; its voices end, and calls on them do nothing.
        rig.clip.reset();
        for (int turn = 0; turn < 10; ++turn)
            rig.audio.Update();
        Require(!second->IsPlaying(), "Releasing the clip ends its sound.");
        static_cast<void>(second->Restart(At(source.rate * std::uint64_t{30}, source.rate), nullptr));
        const Clock::time_point begin = Clock::now();
        while (second->PreparationState() == AudioPreparationStatus{AudioPreparationState::Loading})
        {
            Require(MillisecondsSince(begin) < 5000.0, "A voice whose clip is gone does not wait for ever.");
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        second.reset();
    }

    // In real time, with the thread that mixes on its own: seconds of playing with jumps in between.
    void KeepsUpInRealTime(const std::filesystem::path& path, const Source& source)
    {
        Rig rig;
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::NoSound, source.rate, BlockSeconds);
        Load(rig, path, AudioLoadMode::StreamAsyncBuffered);
        std::string error;
        rig.voice = Made(rig.clip->Play({}, nullptr), error);
        Require(rig.voice != nullptr, error);
        std::mt19937_64 random(9);
        double longest = 0.0;
        for (int round = 0; round < 12; ++round)
        {
            AudioPlaybackSettings settings = At(random() % (source.Frames() - source.rate * std::uint64_t{10}), source.rate);
            settings.pitch = round % 3 == 2 ? 2.0F : 1.0F;
            Require(!rig.voice->Restart(settings, nullptr), "A restart is accepted.");
            longest = std::max(longest, WaitForVoice(rig));
            const Clock::time_point begin = Clock::now();
            while (MillisecondsSince(begin) < 700.0)
            {
                rig.audio.Update();
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
            }
        }
        std::cout << "In real time: the longest wait for a place " << longest << " ms\n";
        rig.voice.reset();
        rig.clip.reset();
        RequireNoGap(rig, "Real time");
    }

    // Clips let go of in every state: their files can be moved at once, and no handle or memory stays.
    void LetsGoOfFiles(const std::filesystem::path& path, const Source& source)
    {
        constexpr int Rounds = 60;
        Rig rig;
        Start(rig, PhantomAudioTestedBackend, AudioOutputBackend::NoSound, source.rate, BlockSeconds);
        const std::filesystem::path copy = std::filesystem::path(path).replace_extension(".copy.mp3");
        const std::filesystem::path moved = std::filesystem::path(path).replace_extension(".moved.mp3");
        std::string error;
        DWORD handlesBefore{}, handlesAfter{};
        for (int round = 0; round < Rounds; ++round)
        {
            std::filesystem::copy_file(path, copy, std::filesystem::copy_options::overwrite_existing);
            rig.clip = Made(rig.audio.LoadSound(copy, AudioLoadMode::StreamAsyncBuffered), error);
            Require(rig.clip != nullptr, error);
            const int state = round % 4;
            if (state >= 1)
                WaitForClip(rig);
            if (state >= 2)
            {
                rig.voice = Made(rig.clip->Play(At(state == 3 ? source.rate * std::uint64_t{80} : 0, source.rate), nullptr), error);
                Require(rig.voice != nullptr, error);
                rig.audio.Update();
                static_cast<void>(rig.voice->Stop());
                rig.voice.reset();
            }
            rig.audio.DiscardClip(std::move(rig.clip));
            rig.audio.ReleaseRetiredClips();
            std::error_code failed;
            std::filesystem::rename(copy, moved, failed);
            Require(!failed, "The file of a released clip can be moved (state " + std::to_string(state) + "): " + failed.message());
            std::filesystem::remove(moved, failed);
            if (round == Rounds / 3)
                GetProcessHandleCount(GetCurrentProcess(), &handlesBefore);
        }
        GetProcessHandleCount(GetCurrentProcess(), &handlesAfter);
        std::cout << "Released " << Rounds << " clips; handles " << handlesBefore << " -> " << handlesAfter << '\n';
        Require(handlesAfter <= handlesBefore + 8, "Released clips leave no handle behind.");
    }

    double PrivateMebibytes()
    {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
        return static_cast<double>(counters.PrivateUsage) / (1024.0 * 1024.0);
    }

    // The time until a clip is ready and until a far place is, and the memory: reported, for the two backends.
    void Measure(const TestedBackend& backend, const std::filesystem::path& path, const Source& source, const double seconds,
                 const AudioLoadMode mode, const char* const modeName)
    {
        Rig rig;
        Start(rig, backend, AudioOutputBackend::NoSound, source.rate, PcmBlockStream::BlockSeconds);
        const double before = PrivateMebibytes();
        const Clock::time_point begin = Clock::now();
        Load(rig, path, mode);
        const double ready = MillisecondsSince(begin);
        std::string error;
        rig.voice = Made(rig.clip->Play({}, nullptr), error);
        Require(rig.voice != nullptr, error);
        static_cast<void>(WaitForVoice(rig));
        const double memory = PrivateMebibytes() - before;
        const auto seek = [&](const double share) {
            const auto frame = static_cast<std::uint64_t>(seconds * share * source.rate);
            const Clock::time_point asked = Clock::now();
            Require(!rig.voice->Restart(At(frame, source.rate), nullptr), "A restart is accepted.");
            static_cast<void>(WaitForVoice(rig));
            return MillisecondsSince(asked);
        };
        const double inFirst = seek(0.2);
        const double outside = seek(0.9);
        std::cout << "  " << backend.name << ' ' << modeName << ' ' << seconds / 60.0 << " min: ready in " << ready
                  << " ms, " << memory << " MiB, a place at 20% in " << inFirst << " ms, at 90% in " << outside << " ms\n";
        rig.voice.reset();
        rig.clip.reset();
        rig.audio.ReleaseRetiredClips();
    }
}

int TestMixerStreams()
{
    try
    {
        const auto fixture = std::filesystem::path(__FILE__).parent_path() / "Fixtures/PaddedTone.mp3";
        {
            const LongMp3 file(fixture, SourceSeconds);
            const Source source = Decode(file.Path());
            PlaysTheSource(file.Path(), source, 1.0F);
            PlaysTheSource(file.Path(), source, 2.0F);
            RestartsAnywhere(file.Path(), source);
            WaitsAndGivesWay(file.Path(), source);
            KeepsUpInRealTime(file.Path(), source);
            LetsGoOfFiles(file.Path(), source);
        }
        constexpr int MinuteSeconds = 60;
        for (const int minutes : {5, 15})
        {
            const LongMp3 file(fixture, minutes * MinuteSeconds);
            Source format;
            format.rate = 44'100;
            for (const TestedBackend& backend : TestedBackends)
            {
                Measure(backend, file.Path(), format, minutes * MinuteSeconds, AudioLoadMode::StreamAsyncAccurate, "whole");
                Measure(backend, file.Path(), format, minutes * MinuteSeconds, AudioLoadMode::StreamAsyncBuffered, "blocks");
            }
        }
        std::cout << "Mixer streams passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Mixer streams failed: " << error.what() << '\n';
        return 1;
    }
}

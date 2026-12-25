#include "BlockPlaybackTests.h"
#include "LongMp3.h"
#include "StoppingPcm.h"
#include "PhantomCore.h"
#include "AudioBackends.h"
#include "AudioResults.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace PhantomCore;

namespace
{
    // Short blocks, so many change places in a few seconds of playing.
    constexpr double BlockSeconds = 3.0;
    constexpr double PlayedSeconds = 22.0, FastSeconds = 24.0;
    constexpr float FastPitch = 2.0F;

    void Require(const bool value, const std::string& message)
    {
        if (!value)
            throw std::runtime_error(message);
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
        return source;
    }

    // What the mixer gives out from Start on, kept. Nothing is allocated on the mixer's thread.
    class MixTap final : public IAudioMixObserver
    {
    public:
        MixTap(const std::uint32_t channels, const std::size_t frames) : channels_(channels), samples_(frames * channels) {}
        void Start() noexcept { started_.store(true, std::memory_order_release); }
        [[nodiscard]] bool Full() const noexcept { return filled_.load(std::memory_order_acquire) == samples_.size(); }
        // Once it is full: the mixer writes no more.
        [[nodiscard]] const std::vector<float>& Samples() const noexcept { return samples_; }

        void OnMixed(const std::span<const float> samples, const std::uint32_t channels) noexcept override
        {
            if (!started_.load(std::memory_order_acquire))
                return;
            const std::size_t at = filled_.load(std::memory_order_relaxed);
            const std::size_t count = std::min(samples.size() / channels * channels_, samples_.size() - at);
            // A mixer that plays nothing gives blocks of one channel: silence, which the memory already is.
            if (channels == channels_)
                std::ranges::copy(samples.first(count), samples_.begin() + static_cast<std::ptrdiff_t>(at));
            filled_.store(at + count, std::memory_order_release);
        }

    private:
        std::uint32_t channels_{};
        std::vector<float> samples_;
        std::atomic<std::size_t> filled_{};
        std::atomic<bool> started_{};
    };

    struct Played
    {
        std::vector<float> samples;
        std::vector<std::string> records;
        // How long playing took; longer than what was heard when the mixer did not keep up.
        double realSeconds{};
    };
    // Plays the source from its start into the silent device, whose mixer runs in real time at the source's rate.
    Played Play(const TestedBackend& backend, const std::filesystem::path& path, const Source& source, const AudioLoadMode mode, const float pitch,
                const double realSeconds)
    {
        MixTap tap(source.channels, static_cast<std::size_t>(realSeconds * source.rate));
        AudioSystem audio;
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::NoSound;
        config.sampleRate = static_cast<int>(source.rate);
        config.streamBlockSeconds = BlockSeconds;
        config.mixObserver = &tap;
        std::string error;
        Require(Done(audio.Initialize(config, backend.system, backend.clip), error), error);
        const auto until = [&](const auto& reached) {
            while (!reached())
            {
                audio.Update();
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
        };
        auto clip = Made(audio.LoadSound(path, mode), error);
        Require(clip != nullptr, error);
        until([&] { return clip->Poll() != AudioClipStatus{AudioClipLoadState::Loading}; });
        AudioPlaybackSettings settings;
        settings.startPaused = true;
        settings.pitch = pitch;
        auto voice = Made(clip->Play(settings, nullptr), error);
        Require(voice != nullptr, error);
        until([&] { return voice->PreparationState() != AudioPreparationStatus{AudioPreparationState::Loading}; });
        const auto started = std::chrono::steady_clock::now();
        tap.Start();
        Require(Done(voice->SetPaused(false), error), error);
        until([&] { return tap.Full(); });
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - started;
        Require(Done(voice->Stop(), error), error);
        voice.reset();
        clip.reset();
        Played played{tap.Samples(), audio.TakeRecords(), took.count()};
        audio.Shutdown();
        return played;
    }

    // The frame of the mix at which the source's frame 0 was heard: where a loud piece of the source is found again.
    std::size_t StartOf(const Played& played, const Source& source)
    {
        constexpr std::size_t PieceFrames = 4096;
        constexpr float Loud = 0.01F, Tolerance = 1e-4F;
        const std::size_t channels = source.channels;
        std::size_t place = source.rate;
        while (std::abs(source.samples.at(place * channels)) < Loud)
            ++place;
        const std::span piece = std::span(source.samples).subspan(place * channels, PieceFrames * channels);
        const std::size_t mixed = played.samples.size() / channels;
        for (std::size_t at = place; at + PieceFrames < mixed; ++at)
            if (std::ranges::equal(piece, std::span(played.samples).subspan(at * channels, piece.size()),
                                   [](const float a, const float b) { return std::abs(a - b) <= Tolerance; }))
                return at - place;
        throw std::runtime_error("The played source is not found in what the mixer gave out.");
    }

    void VerifySame(const Played& played, const Source& source, const std::string& name)
    {
        constexpr float Tolerance = 1e-4F;
        // The fade a voice starts with.
        const std::size_t channels = source.channels, faded = source.rate / 100;
        const std::size_t start = StartOf(played, source);
        const std::size_t frames = std::min(played.samples.size() / channels - start, source.Frames());
        std::size_t different = 0;
        std::optional<std::size_t> first;
        for (std::size_t i = faded * channels; i < frames * channels; ++i)
            if (std::abs(played.samples[start * channels + i] - source.samples[i]) > Tolerance)
            {
                ++different;
                if (!first)
                    first = i / channels;
            }
        const double seconds = static_cast<double>(frames) / source.rate;
        std::cout << name << ": " << seconds << " s heard in " << played.realSeconds << " s, " << static_cast<int>(seconds / BlockSeconds)
                  << " changes of the blocks, " << different << " samples other than the source's\n";
        Require(!first, name + ": what is heard must be the source; it is not from " +
                            std::to_string(first ? static_cast<double>(*first) / source.rate : 0.0) + " s");
    }
    void RequireNoRecords(const Played& played)
    {
        for (const auto& record : played.records)
            Require(record.find("ran out") == std::string::npos, "Blocks that keep up never run out: " + record);
    }

    // An audio system whose block streams read a made-up source that stops decoding (StoppingPcm).
    class StoppingRig
    {
    public:
        // Long blocks: the second one comes slowly (a sixth of its length), so a voice plays for seconds before the
        // source stops there.
        static constexpr double BlockSeconds = 24.0;
        static constexpr PcmFormat Format{2, 48000, 48000ULL * 120};
        static constexpr auto Block = static_cast<std::uint64_t>(BlockSeconds * Format.rate);

        StoppingRig(const TestedBackend& backend, const std::uint64_t stopsAt, const StoppingPcm::Ending ending)
        {
            AudioConfig config;
            config.preferredBackend = AudioOutputBackend::NoSound;
            config.sampleRate = static_cast<int>(Format.rate);
            config.streamBlockSeconds = BlockSeconds;
            config.streamReaderOpener = OpensStoppingPcm(Format, stopsAt, ending);
            std::string error;
            Require(Done(audio.Initialize(config, backend.system, backend.clip), error), error);
            clip = Made(audio.LoadSound(file, AudioLoadMode::StreamAsyncBuffered), error);
            Require(clip != nullptr, error);
        }
        // False when it was not reached in time.
        [[nodiscard]] bool Within(const auto& reached)
        {
            constexpr std::chrono::seconds Limit{30};
            const auto deadline = std::chrono::steady_clock::now() + Limit;
            while (!reached())
            {
                if (std::chrono::steady_clock::now() >= deadline)
                    return false;
                audio.Update();
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            return true;
        }
        [[nodiscard]] bool ClipLoads()
        {
            return Within([&] { return clip->Poll() != AudioClipStatus{AudioClipLoadState::Loading}; });
        }
        [[nodiscard]] bool VoiceSettles()
        {
            return Within([&] { return voice->PreparationState() != AudioPreparationStatus{AudioPreparationState::Loading}; });
        }

        const std::filesystem::path file = std::filesystem::temp_directory_path() / "phantomcore-made-up.source";
        AudioSystem audio;
        std::unique_ptr<AudioClip> clip;
        std::unique_ptr<AudioVoice> voice;
    };

    // A source that stops before its first block is there: the clip never opens and says why.
    void VerifyNeverOpens(const TestedBackend& backend, const StoppingPcm::Ending ending, const std::string& name)
    {
        StoppingRig rig(backend, StoppingRig::Block / 2, ending);
        Require(rig.ClipLoads(), name + ": a clip whose first block does not come must not load without end.");
        Require(std::holds_alternative<std::string>(rig.clip->Poll()), name + ": it fails with the reason.");
        Require(std::holds_alternative<std::string>(rig.clip->Play({}, nullptr)), name + ": and plays nothing.");
    }

    // A voice is on its way to a place that the source stops before: it must not wait without end.
    void VerifyStopsWhileWaiting(const TestedBackend& backend, const StoppingPcm::Ending ending, const std::string& name)
    {
        constexpr std::uint64_t FarMicroseconds = 90'000'000;
        StoppingRig rig(backend, StoppingRig::Block * 3 / 2, ending);
        Require(rig.ClipLoads(), name + ": the clip opens once its first block is there.");
        AudioPlaybackSettings settings;
        settings.startPaused = true;
        std::string error;
        rig.voice = Made(rig.clip->Play(settings, nullptr), error);
        Require(rig.voice != nullptr && rig.VoiceSettles(), name + ": the voice is ready at the start: " + error);
        settings.startPositionMicroseconds = FarMicroseconds;
        settings.startPaused = false;
        Require(Done(rig.voice->Restart(settings, nullptr), error), error);
        Require(rig.VoiceSettles(), name + ": a voice that waits for a place must not wait without end.");
        const AudioPreparationStatus state = rig.voice->PreparationState();
        Require(std::holds_alternative<std::string>(state) && !std::get<std::string>(state).empty(),
                name + ": a voice whose place never comes says why.");
        // The voice first, then the clip, as every Client lets go of them.
        static_cast<void>(rig.voice->Stop());
        rig.voice.reset();
        rig.clip.reset();
        rig.audio.Update();
    }

    // A clip whose source stops decoding in its second block, while a voice plays it (damaged data, or memory that
    // runs out). The clip says why, a seek afterwards ends with the reason instead of loading without end, a new
    // voice is refused, and releasing the clip leaves a record without a path.
    void VerifyStoppedLoading(const TestedBackend& backend, const StoppingPcm::Ending ending, const std::string& name)
    {
        StoppingRig rig(backend, StoppingRig::Block * 7 / 4, ending);
        AudioSystem& audio = rig.audio;
        std::unique_ptr<AudioClip>& clip = rig.clip;
        std::unique_ptr<AudioVoice>& voice = rig.voice;
        const std::filesystem::path& file = rig.file;
        std::string error;
        const auto within = [&](const auto& reached) { return rig.Within(reached); };
        Require(rig.ClipLoads() && std::holds_alternative<AudioClipLoadState>(clip->Poll()),
                name + ": the clip opens once its first block is there.");
        AudioPlaybackSettings settings;
        settings.startPaused = true;
        voice = Made(clip->Play(settings, nullptr), error);
        Require(voice != nullptr, error);
        Require(within([&] { return voice->PreparationState() != AudioPreparationStatus{AudioPreparationState::Loading}; }) &&
                    voice->PreparationState() == AudioPreparationStatus{AudioPreparationState::Ready},
                name + ": the voice is ready at the start.");
        Require(Done(voice->SetPaused(false), error), error);

        Require(within([&] { return std::holds_alternative<std::string>(clip->Poll()); }),
                name + ": a clip whose source stopped loading must say why.");
        const std::string reason = std::get<std::string>(clip->Poll());
        Require(!reason.empty() && (ending != StoppingPcm::Ending::Failure || reason == StoppingPcm::Reason),
                name + ": the clip's reason is the source's: " + reason);
        Require(std::holds_alternative<std::string>(clip->GetDurationMicroseconds()),
                name + ": a clip that stopped loading has no duration to give.");

        // As a pause menu's Resume does: the voice goes back to a place and is polled until it is prepared.
        settings.startPositionMicroseconds = 1'000'000;
        const auto restarted = voice->Restart(settings, nullptr);
        const auto prepared = [&] { return voice->PreparationState(); };
        Require(restarted.has_value() ||
                    within([&] { return prepared() != AudioPreparationStatus{AudioPreparationState::Loading}; }),
                name + ": a seek after the source stopped must not load without end.");
        Require(restarted.has_value() || std::holds_alternative<std::string>(prepared()),
                name + ": a seek after the source stopped ends with the reason.");
        Require(std::holds_alternative<std::string>(clip->Play(settings, nullptr)),
                name + ": a clip that stopped loading starts no new voice.");

        static_cast<void>(voice->Stop());
        voice.reset();
        clip.reset();
        bool recorded = false;
        for (const std::string& record : audio.TakeRecords())
        {
            recorded = recorded || record.find("stopped loading") != std::string::npos;
            Require(record.find(file.parent_path().string()) == std::string::npos && record.find(":\\") == std::string::npos,
                    name + ": a record names no folder: " + record);
        }
        Require(recorded, name + ": releasing the clip records that its source stopped loading.");
        audio.Shutdown();
        std::cout << name << ": the clip, a seek and the record say that the source stopped loading\n";
    }
} // namespace

int TestBlockPlayback(const char* const path)
{
    try
    {
        const auto fixture = std::filesystem::path(__FILE__).parent_path() / "Fixtures/PaddedTone.mp3";
        constexpr int FixtureTimes = 60;
        const LongMp3 generated(fixture, FixtureTimes);
        const std::filesystem::path file = path != nullptr
            ? std::filesystem::path(std::u8string_view{reinterpret_cast<const char8_t*>(path)}) : generated.Path();
        const Source source = Decode(file);
        Require(source.Frames() > static_cast<std::size_t>(source.rate * 2 * FastSeconds), "The test source is long enough.");
        for (const TestedBackend& backend : TestedBackends)
        {
            const std::string name = backend.name;
            // The comparison itself, with a source that is in memory whole.
            VerifySame(Play(backend, file, source, AudioLoadMode::StreamAsyncAccurate, 1.0F, BlockSeconds * 2), source,
                       name + ", whole source");
            const Played blocks = Play(backend, file, source, AudioLoadMode::StreamAsyncBuffered, 1.0F, PlayedSeconds);
            VerifySame(blocks, source, name + ", blocks of " + std::to_string(static_cast<int>(BlockSeconds)) + " s");
            RequireNoRecords(blocks);
            // Read faster, the blocks change places more often; the resampled mix has no source to be compared with.
            RequireNoRecords(Play(backend, file, source, AudioLoadMode::StreamAsyncBuffered, FastPitch, FastSeconds / FastPitch));
            for (const auto ending : {StoppingPcm::Ending::Failure, StoppingPcm::Ending::OutOfMemory})
            {
                const std::string stopped = name + (ending == StoppingPcm::Ending::Failure ? ", damaged data" : ", no memory");
                VerifyNeverOpens(backend, ending, stopped);
                VerifyStopsWhileWaiting(backend, ending, stopped);
                VerifyStoppedLoading(backend, ending, stopped);
            }
        }
        std::cout << "Block playback passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Block playback test failed: " << error.what() << '\n';
        return 1;
    }
}

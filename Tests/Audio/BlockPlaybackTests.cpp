#include "BlockPlaybackTests.h"
#include "LongMp3.h"
#include "PhantomCore.h"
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
    Played Play(const std::filesystem::path& path, const Source& source, const AudioLoadMode mode, const float pitch,
                const double realSeconds, const AudioBackendFactory backend = CreateFmodAudioBackend,
                const AudioClipBackendFactory clipBackend = CreateFmodAudioClipBackend)
    {
        MixTap tap(source.channels, static_cast<std::size_t>(realSeconds * source.rate));
        AudioSystem audio;
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::NoSound;
        config.sampleRate = static_cast<int>(source.rate);
        config.streamBlockSeconds = BlockSeconds;
        config.mixObserver = &tap;
        std::string error;
        Require(Done(audio.Initialize(config, backend, clipBackend), error), error);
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
        // The fade FMOD starts a voice with.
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
        // The comparison itself, with a source that is in memory whole.
        VerifySame(Play(file, source, AudioLoadMode::StreamAsyncAccurate, 1.0F, BlockSeconds * 2), source, "Whole source");
        const Played blocks = Play(file, source, AudioLoadMode::StreamAsyncBuffered, 1.0F, PlayedSeconds);
        VerifySame(blocks, source, "Blocks of " + std::to_string(static_cast<int>(BlockSeconds)) + " s");
        RequireNoRecords(blocks);
        // Read faster, the blocks change places more often; the resampled mix has no source to be compared with.
        RequireNoRecords(Play(file, source, AudioLoadMode::StreamAsyncBuffered, FastPitch, FastSeconds / FastPitch));
        const Played mixer = Play(file, source, AudioLoadMode::StreamAsyncBuffered, 1.0F, PlayedSeconds,
                                  CreateMixerAudioBackend, CreateMixerAudioClipBackend);
        VerifySame(mixer, source, "The mixer backend's blocks");
        RequireNoRecords(mixer);
        RequireNoRecords(Play(file, source, AudioLoadMode::StreamAsyncBuffered, FastPitch, FastSeconds / FastPitch,
                              CreateMixerAudioBackend, CreateMixerAudioClipBackend));
        std::cout << "Block playback passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Block playback test failed: " << error.what() << '\n';
        return 1;
    }
}

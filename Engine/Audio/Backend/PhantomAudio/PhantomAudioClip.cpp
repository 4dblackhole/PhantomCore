#include "Backend/PhantomAudio/PhantomAudioBackend.h"

#include "Decode/PcmSourceLoad.h"
#include "Processing/StretchedVoice.h"
#include "System/SampleChannelRing.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stop_token>
#include <utility>

namespace PhantomCore
{
namespace
{
    constexpr long double MicrosecondsPerSecond = 1'000'000;
    // No sound of this backend is too long: the limit is the memory a vector can hold.
    constexpr std::size_t MaxSourceSamples = std::numeric_limits<std::ptrdiff_t>::max() / sizeof(float);
    constexpr const char* RefusedMessage = "The mixer refused the change: its command queue is full.";
    // The code a channel reports when the library refused a call on a live voice; the only refusal is a full queue.
    constexpr int RefusedCode = 1;

    // The library reads a clip's decoded PCM where it is and says when it is done with it: after the clip let go of
    // the sound and the last voice that played it ended, or when the library shuts down.
    void ReleasePcm(void* const owner) noexcept
    {
        const std::unique_ptr<DecodedPcm> pcm(static_cast<DecodedPcm*>(owner));
    }

    // What a voice needs to know of the sound it plays.
    struct SoundFormat
    {
        std::uint64_t frames{};
        std::uint32_t sampleRate{};
    };

    [[nodiscard]] PhantomAudio::VoiceStart StartOf(const SoundFormat& format, const AudioPlaybackSettings& settings,
                                                   const IAudioBusBackend* const bus) noexcept
    {
        const auto frame = static_cast<std::uint64_t>(std::llround(
            static_cast<long double>(settings.startPositionMicroseconds) * format.sampleRate / MicrosecondsPerSecond));
        PhantomAudio::VoiceStart start;
        start.bus = PhantomAudioBusIdOf(bus);
        start.volume = settings.volume;
        start.pitch = settings.pitch;
        start.paused = settings.startPaused;
        start.startClock = settings.startDspClock.value_or(PhantomAudio::NoClock);
        start.endClock = settings.endDspClock.value_or(PhantomAudio::NoClock);
        // A place that rounds up to the end plays the last frame.
        start.startFrame = std::min(frame, format.frames - 1);
        return start;
    }

    [[nodiscard]] SampleChannelResult ResultOf(const PhantomAudio::Result& result) noexcept
    {
        return result.failure != nullptr ? SampleChannelResult{RefusedCode} : SampleChannelResult{};
    }

    // One voice of the library, as SampleChannelRing holds it. A default handle holds no voice. A voice that ended is
    // not a failure: nothing is left to control.
    class LibraryChannel final
    {
    public:
        LibraryChannel() = default;
        LibraryChannel(std::weak_ptr<PhantomAudio::System> library, const PhantomAudio::VoiceId voice, const bool paused)
            : library_(std::move(library)), voice_(voice), held_(true), paused_(paused)
        {
        }

        [[nodiscard]] bool IsPlaying() const noexcept
        {
            const std::shared_ptr<PhantomAudio::System> library = Live();
            return library != nullptr;
        }
        [[nodiscard]] bool IsPaused() const noexcept { return paused_ && IsPlaying(); }

        [[nodiscard]] SampleChannelResult Stop() noexcept
        {
            if (const std::shared_ptr<PhantomAudio::System> library = Live())
                library->Stop(voice_);
            held_ = false;
            return {};
        }
        [[nodiscard]] SampleChannelResult SetPaused(const bool paused) noexcept
        {
            const std::shared_ptr<PhantomAudio::System> library = Live();
            if (library == nullptr)
                return {};
            if (library->SetPaused(voice_, paused).failure != nullptr)
                return {RefusedCode};
            paused_ = paused;
            return {};
        }
        [[nodiscard]] SampleChannelResult SetVolume(const float volume) noexcept
        {
            const std::shared_ptr<PhantomAudio::System> library = Live();
            return library != nullptr ? ResultOf(library->SetVolume(voice_, volume)) : SampleChannelResult{};
        }
        [[nodiscard]] SampleChannelResult SetPitch(const float pitch) noexcept
        {
            const std::shared_ptr<PhantomAudio::System> library = Live();
            return library != nullptr ? ResultOf(library->SetPitch(voice_, pitch)) : SampleChannelResult{};
        }
        [[nodiscard]] std::optional<std::string> SetDelay(const std::uint64_t startClock,
                                                          const std::optional<std::uint64_t> endClock)
        {
            const std::shared_ptr<PhantomAudio::System> library = Live();
            if (library == nullptr)
                return std::nullopt;
            return ReasonOf(library->SetDelay(voice_, startClock, endClock.value_or(PhantomAudio::NoClock)));
        }
        // Starts the voice over where `start` says, in place. False when the voice has ended: start a new one.
        [[nodiscard]] std::variant<bool, std::string> RestartInPlace(const PhantomAudio::VoiceStart& start)
        {
            const std::shared_ptr<PhantomAudio::System> library = Live();
            if (library == nullptr)
                return false;
            const PhantomAudio::Made<PhantomAudio::VoiceId> restarted = library->Restart(voice_, start);
            if (restarted.failure != nullptr)
                return std::string(restarted.failure);
            voice_ = restarted.id;
            paused_ = start.paused;
            return true;
        }

    private:
        // The library while this handle's voice is still its own; null otherwise.
        [[nodiscard]] std::shared_ptr<PhantomAudio::System> Live() const noexcept
        {
            if (!held_)
                return nullptr;
            std::shared_ptr<PhantomAudio::System> library = library_.lock();
            const bool live = library != nullptr && library->IsPlaying(voice_);
            return live ? library : nullptr;
        }

        // Observed: the backend owns the library.
        std::weak_ptr<PhantomAudio::System> library_;
        PhantomAudio::VoiceId voice_;
        bool held_{};
        bool paused_{};
    };
    static_assert(SampleChannel<LibraryChannel>);

    [[nodiscard]] std::optional<std::string> RefusalOf(const std::optional<int> error)
    {
        return error ? std::optional<std::string>(RefusedMessage) : std::nullopt;
    }

    // What a clip's voices start from: the library to play on and the sound to play.
    struct VoiceOrigin
    {
        std::weak_ptr<PhantomAudio::System> library;
        PhantomAudio::SoundId sound;
        SoundFormat format;

        [[nodiscard]] std::variant<LibraryChannel, std::string> Start(const AudioPlaybackSettings& settings,
                                                                      const IAudioBusBackend* const bus) const
        {
            const std::shared_ptr<PhantomAudio::System> live = library.lock();
            if (live == nullptr)
                return std::string(PhantomAudioGoneMessage);
            const PhantomAudio::Made<PhantomAudio::VoiceId> started = live->Play(sound, StartOf(format, settings, bus));
            if (started.failure != nullptr)
                return std::string(started.failure);
            return LibraryChannel(library, started.id, settings.startPaused);
        }
    };

    // A sample's voice: a restart starts another voice and the earlier one's tail goes on (SampleChannelRing).
    class LibrarySampleVoice final : public IAudioVoiceBackend
    {
    public:
        LibrarySampleVoice(VoiceOrigin origin, LibraryChannel first) : origin_(std::move(origin)), channels_(first) {}

        [[nodiscard]] bool IsPlaying() const noexcept override { return channels_.IsPlaying(); }
        [[nodiscard]] std::size_t SoundingChannels() const noexcept override { return channels_.SoundingCount(); }
        [[nodiscard]] std::optional<std::string> Restart(const AudioPlaybackSettings& settings,
                                                         IAudioBusBackend* const bus) override
        {
            std::variant<LibraryChannel, std::string> started = origin_.Start(settings, bus);
            if (std::string* const reason = std::get_if<std::string>(&started))
                return std::move(*reason);
            LibraryChannel channel = std::get<LibraryChannel>(started);
            const std::optional<int> refused = channels_.Start(channel);
            if (refused)
                static_cast<void>(channel.Stop());
            return RefusalOf(refused);
        }
        [[nodiscard]] std::optional<std::string> Stop() override { return RefusalOf(channels_.Stop()); }
        [[nodiscard]] std::optional<std::string> SetPaused(const bool paused) override
        {
            return RefusalOf(channels_.SetPaused(paused));
        }
        [[nodiscard]] std::optional<std::string> SetVolume(const float volume) override
        {
            return RefusalOf(channels_.SetVolume(volume));
        }
        [[nodiscard]] std::optional<std::string> SetPitch(const float pitch) override
        {
            return RefusalOf(channels_.SetPitch(pitch));
        }
        [[nodiscard]] std::optional<std::string> SetDelay(const std::uint64_t startDspClock,
                                                          const std::optional<std::uint64_t> endDspClock) override
        {
            return channels_.Newest().SetDelay(startDspClock, endDspClock);
        }

    private:
        VoiceOrigin origin_;
        SampleChannelRing<LibraryChannel> channels_;
    };

    // A stream's voice: one voice of the library, and a restart moves it (the earlier place is cut).
    class LibraryStreamVoice final : public IAudioVoiceBackend
    {
    public:
        LibraryStreamVoice(VoiceOrigin origin, LibraryChannel channel) : origin_(std::move(origin)), channel_(channel) {}
        ~LibraryStreamVoice() override { static_cast<void>(channel_.Stop()); }
        LibraryStreamVoice(const LibraryStreamVoice&) = delete;
        LibraryStreamVoice& operator=(const LibraryStreamVoice&) = delete;

        [[nodiscard]] bool IsPlaying() const noexcept override { return channel_.IsPlaying(); }
        [[nodiscard]] std::optional<std::string> Restart(const AudioPlaybackSettings& settings,
                                                         IAudioBusBackend* const bus) override
        {
            std::variant<bool, std::string> moved = channel_.RestartInPlace(StartOf(origin_.format, settings, bus));
            if (std::string* const reason = std::get_if<std::string>(&moved))
                return std::move(*reason);
            if (std::get<bool>(moved))
                return std::nullopt;
            std::variant<LibraryChannel, std::string> started = origin_.Start(settings, bus);
            if (std::string* const reason = std::get_if<std::string>(&started))
                return std::move(*reason);
            channel_ = std::get<LibraryChannel>(started);
            return std::nullopt;
        }
        [[nodiscard]] std::optional<std::string> Stop() override { return RefusalOf(channel_.Stop().error); }
        [[nodiscard]] std::optional<std::string> SetPaused(const bool paused) override
        {
            return RefusalOf(channel_.SetPaused(paused).error);
        }
        [[nodiscard]] std::optional<std::string> SetVolume(const float volume) override
        {
            return RefusalOf(channel_.SetVolume(volume).error);
        }
        [[nodiscard]] std::optional<std::string> SetPitch(const float pitch) override
        {
            return RefusalOf(channel_.SetPitch(pitch).error);
        }
        [[nodiscard]] std::optional<std::string> SetDelay(const std::uint64_t startDspClock,
                                                          const std::optional<std::uint64_t> endDspClock) override
        {
            return channel_.SetDelay(startDspClock, endDspClock);
        }

    private:
        VoiceOrigin origin_;
        LibraryChannel channel_;
    };

    struct LoadingStage
    {
        PcmSourceLoad load;
    };
    struct ReadyStage
    {
        // The library's sound that reads the decoded PCM; it gives the PCM back to ReleasePcm.
        PhantomAudio::SoundId sound;
        SoundFormat format;
        std::uint64_t sourceDuration{};
    };
    struct FailedStage
    {
        std::string reason;
    };

    // A clip decoded whole into memory, whatever the load mode. The mode decides when the caller is let go (async or
    // not) and how a voice restarts (sample or stream).
    class PhantomAudioClip final : public IAudioClipBackend
    {
    public:
        PhantomAudioClip(std::weak_ptr<PhantomAudio::System> library, const std::filesystem::path& path,
                         const AudioLoadMode mode)
            : library_(std::move(library)), mode_(mode),
              stage_(LoadingStage{PcmSourceLoad(path, IsAsyncLoadMode(mode), MaxSourceSamples, stretchRate_,
                                                cancellation_.get_token())})
        {
        }
        // Releasing a clip stops its sounds. A worker still loading is stopped and waited for.
        ~PhantomAudioClip() override
        {
            cancellation_.request_stop();
            const ReadyStage* const ready = std::get_if<ReadyStage>(&stage_);
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            if (ready != nullptr && library != nullptr)
                library->ReleaseSound(ready->sound);
        }
        PhantomAudioClip(const PhantomAudioClip&) = delete;
        PhantomAudioClip& operator=(const PhantomAudioClip&) = delete;

        [[nodiscard]] std::optional<std::string> PrepareTimeStretch(const double rate) override
        {
            if (!std::isfinite(rate) || rate < 0.5 || rate > 2.0)
                return "Time-stretch rate must be 0.5..2.0.";
            LoadingStage* const loading = std::get_if<LoadingStage>(&stage_);
            if (loading == nullptr || !loading->load.IsDecoding())
                return "Time stretch must be configured before polling the clip.";
            stretchRate_ = rate;
            loading->load.SetStretchRate(rate);
            return std::nullopt;
        }
        [[nodiscard]] std::variant<std::uint64_t, std::string> GetDurationMicroseconds() const override
        {
            if (std::optional<std::string> reason = WhyNotReady(ReachedState()))
                return std::move(*reason);
            return std::get<ReadyStage>(stage_).sourceDuration;
        }
        [[nodiscard]] AudioClipStatus Poll() override
        {
            if (!library_.expired() && std::holds_alternative<LoadingStage>(stage_))
                AdvanceLoad();
            return ReachedState();
        }
        // Only the workers can stop early; a decoded result that Poll has not published yet is discarded.
        bool CancelLoading() noexcept override
        {
            if (cancellation_.stop_requested())
                return true;
            if (!std::holds_alternative<LoadingStage>(stage_))
                return false;
            cancellation_.request_stop();
            return true;
        }
        [[nodiscard]] std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> Play(
            const AudioPlaybackSettings& settings, IAudioBusBackend* const bus) override
        {
            if (std::optional<std::string> reason = WhyNotReady(Poll()))
                return std::move(*reason);
            const ReadyStage& ready = std::get<ReadyStage>(stage_);
            if (settings.startPositionMicroseconds >= ready.sourceDuration)
                return "Source position is past the clip end.";
            // The stretched PCM's own length: a place in it is the source's place divided by the rate.
            const std::uint64_t physicalDuration =
                PcmDurationMicroseconds(ready.format.frames, ready.format.sampleRate);
            if (physicalDuration == 0)
                return "The PCM source is too short to play.";
            AudioPlaybackSettings mapped = settings;
            mapped.startPositionMicroseconds =
                std::min(static_cast<std::uint64_t>(settings.startPositionMicroseconds / stretchRate_),
                         physicalDuration - 1);
            std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> voice = Start(ready, mapped, bus);
            if (std::holds_alternative<std::string>(voice) || stretchRate_ == 1.0)
                return voice;
            return std::make_unique<StretchedVoice>(std::get<std::unique_ptr<IAudioVoiceBackend>>(std::move(voice)),
                                                    stretchRate_, ready.sourceDuration, physicalDuration);
        }

    private:
        [[nodiscard]] static std::optional<std::string> WhyNotReady(AudioClipStatus status)
        {
            if (std::string* const reason = std::get_if<std::string>(&status))
                return std::move(*reason);
            if (std::get<AudioClipLoadState>(status) == AudioClipLoadState::Loading)
                return "The PCM source is still loading.";
            return std::nullopt;
        }
        [[nodiscard]] AudioClipStatus ReachedState() const
        {
            if (const FailedStage* const failed = std::get_if<FailedStage>(&stage_))
                return failed->reason;
            if (library_.expired())
                return std::string("The PCM clip no longer belongs to a live audio system.");
            return std::holds_alternative<ReadyStage>(stage_) ? AudioClipLoadState::Ready : AudioClipLoadState::Loading;
        }
        void AdvanceLoad()
        {
            PcmSourceLoad::Step step = std::get<LoadingStage>(stage_).load.Advance();
            if (std::string* const failed = std::get_if<std::string>(&step))
            {
                stage_ = FailedStage{std::move(*failed)};
                return;
            }
            PcmSourceLoad::Loaded* const loaded = std::get_if<PcmSourceLoad::Loaded>(&step);
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            if (loaded == nullptr || library == nullptr)
                return;
            const std::uint64_t sourceDuration = loaded->sourceDurationMicroseconds;
            std::unique_ptr<DecodedPcm> pcm = std::make_unique<DecodedPcm>(std::move(loaded->pcm));
            const SoundFormat format{pcm->samples.size() / pcm->channels, pcm->rate};
            const PhantomAudio::Made<PhantomAudio::SoundId> made = library->CreateSound(PhantomAudio::PcmMemory{
                .samples = pcm->samples.data(),
                .frames = format.frames,
                .channels = pcm->channels,
                .sampleRate = format.sampleRate,
                .release = &ReleasePcm,
                .owner = pcm.get()});
            // A sound the library refused stays this clip's, and goes with `pcm`.
            if (made.failure != nullptr)
            {
                stage_ = FailedStage{made.failure};
                return;
            }
            static_cast<void>(pcm.release()); // style-allow(release): the library's now; it hands it to ReleasePcm
            stage_ = ReadyStage{made.id, format, sourceDuration};
        }
        [[nodiscard]] std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> Start(
            const ReadyStage& ready, const AudioPlaybackSettings& settings, const IAudioBusBackend* const bus) const
        {
            VoiceOrigin origin{library_, ready.sound, ready.format};
            std::variant<LibraryChannel, std::string> started = origin.Start(settings, bus);
            if (std::string* const reason = std::get_if<std::string>(&started))
                return std::move(*reason);
            const bool sample = mode_ == AudioLoadMode::Sample || mode_ == AudioLoadMode::SampleAsync;
            if (sample)
                return std::make_unique<LibrarySampleVoice>(std::move(origin), std::get<LibraryChannel>(started));
            return std::make_unique<LibraryStreamVoice>(std::move(origin), std::get<LibraryChannel>(started));
        }

        // Observed: the backend owns the library and can shut down before the Client lets go of the clip.
        std::weak_ptr<PhantomAudio::System> library_;
        AudioLoadMode mode_;
        // Stopped by CancelLoading or the destructor; once stop_requested, nothing more is published.
        std::stop_source cancellation_;
        double stretchRate_{1.0};
        // Advanced only by Poll on the Client thread. Declared after cancellation_, whose token the load takes.
        std::variant<LoadingStage, ReadyStage, FailedStage> stage_;
    };
}

std::unique_ptr<IAudioBackend> CreatePhantomAudioBackend()
{
    return std::make_unique<PhantomAudioBackend>();
}

std::variant<std::unique_ptr<IAudioClipBackend>, std::string> CreatePhantomAudioClipBackend(
    IAudioBackend& backend, const std::filesystem::path& path, const AudioLoadMode loadMode)
{
    // The two factories are given to AudioSystem as a pair, so the backend is this one.
    auto clip = std::make_unique<PhantomAudioClip>(static_cast<PhantomAudioBackend&>(backend).Library(), path, loadMode);
    if (!IsAsyncLoadMode(loadMode))
    {
        AudioClipStatus status = clip->Poll();
        if (std::string* const reason = std::get_if<std::string>(&status))
            return std::move(*reason);
    }
    return clip;
}
} // namespace PhantomCore

#include "Backend/PhantomAudio/PhantomAudioBackend.h"

#include "Decode/PcmBlockStream.h"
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
    constexpr const char* PastEndMessage = "Source position is past the clip end.";
    constexpr const char* RefusedMessage = "The mixer refused the change: its command queue is full.";
    // The code a channel reports when the library refused a call on a live voice; the only refusal is a full queue.
    constexpr int RefusedCode = 1;

    // The library reads a clip's decoded PCM where it is and says when it is done with it: after the clip let go of
    // the sound and the last voice that played it ended, or when the library shuts down.
    struct PcmOwner
    {
        DecodedPcm pcm;
        // Lives in the core beside the library that hands this back, and longer than it. The library calls ReleasePcm
        // on the thread that calls it; the anchor locks its list anyway.
        Borrowed<BackgroundRelease> release;
    };
    void ReleasePcm(void* const owner) noexcept
    {
        const std::unique_ptr<PcmOwner> held(static_cast<PcmOwner*>(owner));
        held->release->Take(std::move(held->pcm.samples));
    }

    // A file read in blocks, as the library's stream. The library calls Prepare and Copy on its own thread until the
    // sound is released; the clip's calls on the stream meanwhile are safe (PcmBlockStream locks).
    class BlockFeed final
    {
    public:
        BlockFeed(const std::filesystem::path& path, const double blockSeconds, SeekablePcmOpener open)
            : stream_(path, blockSeconds, std::move(open))
        {
        }

        [[nodiscard]] PcmBlockStream& Stream() noexcept { return stream_; }
        // Why the source does not load, or no longer.
        [[nodiscard]] std::optional<std::string> WhyStopped()
        {
            PcmBlockStream::State state = stream_.Current();
            if (std::string* const reason = std::get_if<std::string>(&state))
                return std::move(*reason);
            return std::nullopt;
        }

        static PhantomAudio::Readiness Prepare(void* const owner, const std::uint64_t frame) noexcept
        {
            BlockFeed& feed = *static_cast<BlockFeed*>(owner);
            if (feed.WhyStopped())
                return PhantomAudio::Readiness::Failed;
            // Never Arrive: then the stream takes the place from here alone, and the library's reading ahead does not
            // move it.
            if (feed.asked_ != frame)
                feed.stream_.Request(frame);
            feed.asked_ = frame;
            return feed.stream_.Available(frame) ? PhantomAudio::Readiness::Ready : PhantomAudio::Readiness::Waiting;
        }
        static std::uint32_t Copy(void* const owner, const std::uint64_t frame, float* const samples,
                                  const std::uint32_t frames) noexcept
        {
            BlockFeed& feed = *static_cast<BlockFeed*>(owner);
            const std::size_t count = static_cast<std::size_t>(frames) * feed.channels_;
            return static_cast<std::uint32_t>(feed.stream_.Read(frame, {samples, count}));
        }
        // The library's stream of this feed, which must outlive the sound made of it.
        [[nodiscard]] PhantomAudio::PcmStream Describe(const PcmFormat& format) noexcept
        {
            channels_ = format.channels;
            return {.frames = format.frames,
                    .channels = format.channels,
                    .sampleRate = format.rate,
                    .prepare = &Prepare,
                    .read = &Copy,
                    .owner = this};
        }

    private:
        PcmBlockStream stream_;
        // Set before the library knows the feed.
        std::uint32_t channels_{};
        // The place the stream was asked for last; the library's thread only.
        std::optional<std::uint64_t> asked_;
    };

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
        // Whether a stream's samples are there for the voice; Ready for every other sound and for a voice that ended.
        [[nodiscard]] PhantomAudio::Readiness PlaceReadiness() const noexcept
        {
            const std::shared_ptr<PhantomAudio::System> library = Live();
            return library != nullptr ? library->VoiceReadiness(voice_) : PhantomAudio::Readiness::Ready;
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

        // A place at the end or past it is refused, also when a voice starts over.
        [[nodiscard]] bool IsPastEnd(const AudioPlaybackSettings& settings) const noexcept
        {
            return settings.startPositionMicroseconds >= PcmDurationMicroseconds(format.frames, format.sampleRate);
        }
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
            if (origin_.IsPastEnd(settings))
                return PastEndMessage;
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

    // A stream's voice: one voice of the library, and a restart moves it (the earlier place is cut). Of a clip read in
    // blocks, a start waits in silence until its place is there; the library lets it go in an update.
    class LibraryStreamVoice final : public IAudioVoiceBackend
    {
    public:
        LibraryStreamVoice(VoiceOrigin origin, LibraryChannel channel, std::weak_ptr<BlockFeed> feed)
            : origin_(std::move(origin)), channel_(channel), feed_(std::move(feed))
        {
        }
        ~LibraryStreamVoice() override { static_cast<void>(channel_.Stop()); }
        LibraryStreamVoice(const LibraryStreamVoice&) = delete;
        LibraryStreamVoice& operator=(const LibraryStreamVoice&) = delete;

        [[nodiscard]] AudioPreparationStatus PreparationState() override
        {
            const PhantomAudio::Readiness readiness = channel_.PlaceReadiness();
            if (readiness == PhantomAudio::Readiness::Waiting)
                return AudioPreparationState::Loading;
            if (readiness == PhantomAudio::Readiness::Failed)
                return WhyFailed();
            return AudioPreparationState::Ready;
        }
        [[nodiscard]] bool IsPlaying() const noexcept override { return channel_.IsPlaying(); }
        [[nodiscard]] std::optional<std::string> Restart(const AudioPlaybackSettings& settings,
                                                         IAudioBusBackend* const bus) override
        {
            if (origin_.IsPastEnd(settings))
                return PastEndMessage;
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
        [[nodiscard]] std::string WhyFailed() const
        {
            const std::shared_ptr<BlockFeed> feed = feed_.lock();
            std::optional<std::string> reason = feed != nullptr ? feed->WhyStopped() : std::nullopt;
            return reason ? std::move(*reason) : std::string("The clip of the sound was released.");
        }

        VoiceOrigin origin_;
        LibraryChannel channel_;
        // Observed: the clip owns it and may go first. Empty for a clip that is in memory whole.
        std::weak_ptr<BlockFeed> feed_;
    };

    // Workers decode the whole file and (when a rate was set) stretch it.
    struct LoadingStage
    {
        PcmSourceLoad load;
    };
    // The start of the file is decoded into blocks.
    struct BufferingStage
    {
        // Shared only to be observed by the clip's voices.
        std::shared_ptr<BlockFeed> feed;
    };
    struct ReadyStage
    {
        // The library's sound: it reads the decoded PCM, which it gives back to ReleasePcm, or the feed.
        PhantomAudio::SoundId sound;
        SoundFormat format;
        std::uint64_t sourceDuration{};
        // As BufferingStage::feed; null for PCM in memory. The sound is released before it.
        std::shared_ptr<BlockFeed> feed;
    };
    struct FailedStage
    {
        std::string reason;
    };

    // A clip decoded whole into memory, or read in blocks (StreamAsyncBuffered, unless the file cannot be read so or is
    // stretched). The mode decides when the caller is let go (async or not) and how a voice restarts (sample or stream).
    class PhantomAudioClip final : public IAudioClipBackend
    {
    public:
        PhantomAudioClip(std::weak_ptr<PhantomAudioCore> core, const std::filesystem::path& path, const AudioLoadMode mode)
            : core_(std::move(core)), mode_(mode), path_(path), stage_(FirstStage())
        {
        }
        // Releasing a clip stops its sounds. A worker still decoding the whole file is stopped and waited for; a file
        // read in blocks and large PCM go on the release thread.
        ~PhantomAudioClip() override
        {
            cancellation_.request_stop();
            ReleaseStage();
        }
        PhantomAudioClip(const PhantomAudioClip&) = delete;
        PhantomAudioClip& operator=(const PhantomAudioClip&) = delete;

        [[nodiscard]] std::optional<std::string> PrepareTimeStretch(const double rate) override
        {
            if (!std::isfinite(rate) || rate < 0.5 || rate > 2.0)
                return "Time-stretch rate must be 0.5..2.0.";
            LoadingStage* const loading = std::get_if<LoadingStage>(&stage_);
            const bool decoding = loading != nullptr && loading->load.IsDecoding();
            if (!decoding && !std::holds_alternative<BufferingStage>(stage_))
                return "Time stretch must be configured before polling the clip.";
            stretchRate_ = rate;
            if (loading != nullptr)
                loading->load.SetStretchRate(rate);
            // The stretch works on the whole source.
            else if (rate != 1.0)
                DecodeWhole();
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
            if (!core_.expired() && std::holds_alternative<BufferingStage>(stage_))
                AdvanceBuffering();
            else if (!core_.expired() && std::holds_alternative<LoadingStage>(stage_))
                AdvanceLoad();
            return ReachedState();
        }
        // Only the workers can stop early; a decoded result that Poll has not published yet is discarded.
        bool CancelLoading() noexcept override
        {
            if (cancellation_.stop_requested())
                return true;
            if (!IsWorking())
                return false;
            cancellation_.request_stop();
            if (std::holds_alternative<BufferingStage>(stage_))
                Fail(PcmLoadCancelledMessage);
            return true;
        }
        [[nodiscard]] std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> Play(
            const AudioPlaybackSettings& settings, IAudioBusBackend* const bus) override
        {
            if (std::optional<std::string> reason = WhyNotReady(Poll()))
                return std::move(*reason);
            const ReadyStage& ready = std::get<ReadyStage>(stage_);
            if (settings.startPositionMicroseconds >= ready.sourceDuration)
                return PastEndMessage;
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
        using Stage = std::variant<LoadingStage, BufferingStage, ReadyStage, FailedStage>;

        [[nodiscard]] Stage FirstStage() const
        {
            const std::shared_ptr<PhantomAudioCore> core = core_.lock();
            if (mode_ != AudioLoadMode::StreamAsyncBuffered || core == nullptr)
                return StartDecoding();
            return BufferingStage{std::make_shared<BlockFeed>(path_, core->streamBlockSeconds, core->streamReaderOpener)};
        }
        [[nodiscard]] LoadingStage StartDecoding() const
        {
            return {PcmSourceLoad(path_, IsAsyncLoadMode(mode_), MaxSourceSamples, stretchRate_,
                                  cancellation_.get_token())};
        }
        // Leaves the blocks for decoding the whole source.
        void DecodeWhole()
        {
            ReleaseStage();
            stage_ = StartDecoding();
        }
        void Fail(std::string reason)
        {
            ReleaseStage();
            stage_ = FailedStage{std::move(reason)};
        }
        [[nodiscard]] bool IsWorking() const noexcept
        {
            return std::holds_alternative<LoadingStage>(stage_) || std::holds_alternative<BufferingStage>(stage_);
        }
        // Stops the stage's sounds and hands the file read in blocks to the release thread. Without a backend it goes
        // with the stage.
        void ReleaseStage()
        {
            const std::shared_ptr<PhantomAudioCore> core = core_.lock();
            if (core == nullptr)
                return;
            if (ReadyStage* const ready = std::get_if<ReadyStage>(&stage_))
            {
                // Afterwards the library asks nothing of the feed.
                core->library.ReleaseSound(ready->sound);
                if (ready->feed == nullptr)
                    return;
                // The player heard silence from there on. The reason is the decoder's and names no file.
                if (const std::optional<std::string> stopped = ready->feed->WhyStopped())
                    core->records.push_back("a streamed sound stopped loading: " + *stopped);
                core->release.Take(std::move(ready->feed));
            }
            else if (BufferingStage* const buffering = std::get_if<BufferingStage>(&stage_))
                core->release.Take(std::move(buffering->feed));
        }

        // Makes the library's sound once the start of the source is in the blocks. A codec that cannot be read in blocks
        // is decoded whole.
        void AdvanceBuffering()
        {
            const std::shared_ptr<PhantomAudioCore> core = core_.lock();
            BlockFeed& feed = *std::get<BufferingStage>(stage_).feed;
            const PcmBlockStream::State state = feed.Stream().Current();
            if (core == nullptr)
                return;
            if (std::holds_alternative<PcmBlockStream::Unsupported>(state))
            {
                DecodeWhole();
                return;
            }
            if (const std::string* const reason = std::get_if<std::string>(&state))
            {
                Fail(*reason);
                return;
            }
            const PcmFormat* const format = std::get_if<PcmFormat>(&state);
            if (format == nullptr || !feed.Stream().Available(0))
                return;
            if (!IsSupportedPcmFormat(format->channels, format->rate))
            {
                Fail("PCM source has an invalid or changing format.");
                return;
            }
            const PhantomAudio::Made<PhantomAudio::SoundId> made = core->library.CreateStream(feed.Describe(*format));
            if (made.failure != nullptr)
            {
                Fail(made.failure);
                return;
            }
            stage_ = ReadyStage{made.id, SoundFormat{format->frames, format->rate},
                                PcmDurationMicroseconds(format->frames, format->rate),
                                std::move(std::get<BufferingStage>(stage_).feed)};
        }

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
            if (core_.expired())
                return std::string("The PCM clip no longer belongs to a live audio system.");
            const ReadyStage* const ready = std::get_if<ReadyStage>(&stage_);
            if (ready == nullptr)
                return AudioClipLoadState::Loading;
            // The blocks' source can stop loading later. The sound stays, since voices may still play it; it gives
            // silence.
            std::optional<std::string> stopped = ready->feed != nullptr ? ready->feed->WhyStopped() : std::nullopt;
            if (stopped)
                return std::move(*stopped);
            return AudioClipLoadState::Ready;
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
            const std::shared_ptr<PhantomAudioCore> core = core_.lock();
            if (loaded == nullptr || core == nullptr)
                return;
            const std::uint64_t sourceDuration = loaded->sourceDurationMicroseconds;
            std::unique_ptr<PcmOwner> owner = std::make_unique<PcmOwner>(std::move(loaded->pcm), core->release);
            const DecodedPcm& pcm = owner->pcm;
            const SoundFormat format{pcm.samples.size() / pcm.channels, pcm.rate};
            const PhantomAudio::Made<PhantomAudio::SoundId> made = core->library.CreateSound(PhantomAudio::PcmMemory{
                .samples = pcm.samples.data(),
                .frames = format.frames,
                .channels = pcm.channels,
                .sampleRate = format.sampleRate,
                .release = &ReleasePcm,
                .owner = owner.get()});
            // A sound the library refused stays this clip's, and goes with `owner`.
            if (made.failure != nullptr)
            {
                stage_ = FailedStage{made.failure};
                return;
            }
            static_cast<void>(owner.release()); // style-allow(release): the library's now; it hands it to ReleasePcm
            stage_ = ReadyStage{made.id, format, sourceDuration, nullptr};
        }
        [[nodiscard]] std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> Start(
            const ReadyStage& ready, const AudioPlaybackSettings& settings, const IAudioBusBackend* const bus) const
        {
            VoiceOrigin origin{LibraryOf(core_.lock()), ready.sound, ready.format};
            std::variant<LibraryChannel, std::string> started = origin.Start(settings, bus);
            if (std::string* const reason = std::get_if<std::string>(&started))
                return std::move(*reason);
            const bool sample = mode_ == AudioLoadMode::Sample || mode_ == AudioLoadMode::SampleAsync;
            if (sample)
                return std::make_unique<LibrarySampleVoice>(std::move(origin), std::get<LibraryChannel>(started));
            return std::make_unique<LibraryStreamVoice>(std::move(origin), std::get<LibraryChannel>(started), ready.feed);
        }

        // Observed: the backend owns the core and can shut down before the Client lets go of the clip.
        std::weak_ptr<PhantomAudioCore> core_;
        AudioLoadMode mode_;
        // Stopped by CancelLoading or the destructor; once stop_requested, nothing more is published.
        std::stop_source cancellation_;
        double stretchRate_{1.0};
        std::filesystem::path path_;
        // Advanced only by Poll on the Client thread. Declared after cancellation_, whose token the load takes.
        Stage stage_;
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
    auto clip = std::make_unique<PhantomAudioClip>(static_cast<PhantomAudioBackend&>(backend).Core(), path, loadMode);
    if (!IsAsyncLoadMode(loadMode))
    {
        AudioClipStatus status = clip->Poll();
        if (std::string* const reason = std::get_if<std::string>(&status))
            return std::move(*reason);
    }
    return clip;
}
} // namespace PhantomCore

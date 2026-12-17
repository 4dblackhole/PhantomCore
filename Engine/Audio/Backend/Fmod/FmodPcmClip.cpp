#include "FmodPcmClip.h"
#include "FmodAudioClip.h"
#include "Decode/AudioPcmDecoder.h"
#include "Decode/PcmBlockStream.h"
#include "Processing/TimeStretch.h"
#include "System/BackgroundWork.h"

#include <Contract/ContractFailure.h>
#include <cmath>
#include <algorithm>

#include <fmod_errors.h>
#include <chrono>
#include <cstring>
#include <future>
#include <limits>
#include <optional>
#include <new>
#include <stop_token>
#include <string>
#include <variant>
#include <vector>

namespace PhantomCore
{
namespace
{
    struct SourcePcm
    {
        std::uint32_t channels{}, rate{};
        std::vector<float> samples;
    };
    struct SourceCancelled
    {
    };
    // A worker's result: the PCM, a cancelled load, or the reason the file could not be opened (missing, locked,
    // no access) or does not decode into a source this backend plays. All are expected outcomes, so they are values.
    using SourceResult = std::variant<SourcePcm, SourceCancelled, std::string>;
    constexpr const char* CancelledMessage = "PCM source loading was cancelled.";
    constexpr long double MicrosecondsPerSecond = 1'000'000;
    // The most samples one FMOD sound takes: its length is a byte count in an unsigned int.
    constexpr std::size_t MaxSourceSamples = std::numeric_limits<unsigned int>::max() / sizeof(float);

    [[nodiscard]] bool IsSupportedFormat(const std::uint32_t channels, const std::uint32_t rate) noexcept
    {
        const bool supportedChannels = channels != 0 && channels <= 32;
        const bool supportedRate = rate != 0 && rate <= static_cast<std::uint32_t>(std::numeric_limits<int>::max());
        return supportedChannels && supportedRate;
    }

    // A decoded block needs a supported format, whole frames and the same format as the blocks before it.
    [[nodiscard]] bool IsValidBlock(const SourcePcm& pcm, const std::uint32_t channels, const std::uint32_t rate,
                                    const std::size_t sampleCount) noexcept
    {
        if (!IsSupportedFormat(channels, rate) || sampleCount % channels != 0)
            return false;
        const bool formatChanged = pcm.channels != channels || pcm.rate != rate;
        return pcm.rate == 0 || !formatChanged;
    }

    // Why a decoded block cannot join the source, or nothing when it can.
    [[nodiscard]] std::optional<std::string> RefuseBlock(const SourcePcm& pcm, const std::uint32_t channels,
                                                         const std::uint32_t rate, const std::size_t sampleCount)
    {
        if (!IsValidBlock(pcm, channels, rate, sampleCount))
            return "PCM source has an invalid or changing format.";
        if (sampleCount > MaxSourceSamples - pcm.samples.size())
            return "PCM source exceeds the backend's byte-length range.";
        return std::nullopt;
    }

    SourceResult ReadSource(const std::filesystem::path& path, const std::stop_token stop)
    {
        BackgroundWork work("read sound");
        SourcePcm pcm;
        // A refused block stops the decoder through its own token; the clip's cancellation reaches the same token.
        std::stop_source refusal;
        const std::stop_callback cancelled(stop, [&refusal] { refusal.request_stop(); });
        std::optional<std::string> refused;
        std::optional<std::string> failed = TryDecodeAudioPcm(path, refusal.get_token(), [&](const std::uint32_t channels,
                                                                                          const std::uint32_t rate,
                                                                                          const std::span<const float> samples)
        {
            if (refused)
                return;
            refused = RefuseBlock(pcm, channels, rate, samples.size());
            if (refused)
            {
                refusal.request_stop();
                return;
            }
            pcm.channels = channels;
            pcm.rate = rate;
            pcm.samples.insert(pcm.samples.end(), samples.begin(), samples.end());
        });
        if (refused)
            failed = std::move(refused);
        if (failed)
        {
            work.Failed();
            return std::move(*failed);
        }
        if (stop.stop_requested())
        {
            work.Cancelled();
            return SourceCancelled{};
        }
        if (pcm.samples.empty())
        {
            work.Failed();
            return std::string("PCM source contains no audio frames.");
        }
        return pcm;
    }

    bool IsAsync(const AudioLoadMode mode)
    {
        const bool stream = mode == AudioLoadMode::StreamAsync || mode == AudioLoadMode::StreamAsyncAccurate;
        return stream || mode == AudioLoadMode::SampleAsync || mode == AudioLoadMode::StreamAsyncBuffered;
    }

    class StretchedVoice final : public IAudioVoiceBackend
    {
    public:
        StretchedVoice(std::unique_ptr<IAudioVoiceBackend> voice, double rate, std::uint64_t duration, std::uint64_t physicalDuration)
            : voice_(std::move(voice)), rate_(rate), duration_(duration), physicalDuration_(physicalDuration) {}
        AudioPreparationStatus PreparationState() override { return voice_->PreparationState(); }
        bool IsPlaying() const noexcept override { return voice_->IsPlaying(); }
        std::optional<std::string> Restart(const AudioPlaybackSettings &settings, IAudioBusBackend *bus) override
        {
            if (settings.startPositionMicroseconds >= duration_) return "Source position is past the clip end.";
            auto mapped = settings;
            mapped.startPositionMicroseconds = std::min(static_cast<std::uint64_t>(settings.startPositionMicroseconds / rate_), physicalDuration_ - 1);
            return voice_->Restart(mapped, bus);
        }
        std::optional<std::string> Stop() override { return voice_->Stop(); }
        std::optional<std::string> SetPaused(bool v) override { return voice_->SetPaused(v); }
        std::optional<std::string> SetVolume(float v) override { return voice_->SetVolume(v); }
        std::optional<std::string> SetPitch(float v) override { return voice_->SetPitch(v); }
        std::optional<std::string> SetDelay(std::uint64_t a, std::optional<std::uint64_t> b) override { return voice_->SetDelay(a, b); }
    private:
        std::unique_ptr<IAudioVoiceBackend> voice_;
        double rate_;
        std::uint64_t duration_, physicalDuration_;
    };

    // What FMOD reads a block stream through. FMOD calls it on its own threads; the sound is released before it.
    class BlockSource final : public IFmodSeekSource
    {
    public:
        BlockSource(const std::filesystem::path& path, const double blockSeconds) : stream_(path, blockSeconds) {}

        [[nodiscard]] PcmBlockStream& Stream() noexcept { return stream_; }
        [[nodiscard]] bool PrepareSeek(const std::uint64_t microseconds) override
        {
            const auto state = stream_.Current();
            const PcmFormat* const format = std::get_if<PcmFormat>(&state);
            if (format == nullptr)
                return false;
            const auto frame = static_cast<std::uint64_t>(
                std::llround(static_cast<long double>(microseconds) * format->rate / MicrosecondsPerSecond));
            const std::uint64_t place = std::min(frame, format->frames - 1);
            if (requested_ != place)
            {
                requested_ = place;
                stream_.Request(place);
            }
            if (!stream_.Available(place))
                return false;
            requested_.reset();
            return true;
        }

        static FMOD_RESULT F_CALL ReadPcm(FMOD_SOUND* const sound, void* const data, const unsigned int bytes)
        {
            BlockSource* const source = From(sound);
            if (source == nullptr)
                return FMOD_ERR_INVALID_HANDLE;
            const std::span samples{static_cast<float*>(data), bytes / sizeof(float)};
            const std::size_t frames = source->stream_.Read(source->next_, samples);
            const std::size_t given = frames * source->channels_;
            // Frames that are not there yet are silence; the position goes on, so the music stays in time.
            std::ranges::fill(samples.subspan(given), 0.0F);
            source->next_ += samples.size() / source->channels_;
            return FMOD_OK;
        }
        static FMOD_RESULT F_CALL SetPosition(FMOD_SOUND* const sound, int, const unsigned int position,
                                              const FMOD_TIMEUNIT unit)
        {
            BlockSource* const source = From(sound);
            if (source == nullptr)
                return FMOD_ERR_INVALID_HANDLE;
            if (unit != FMOD_TIMEUNIT_PCM)
                return FMOD_ERR_UNSUPPORTED;
            source->next_ = position;
            source->stream_.Arrive(position);
            return FMOD_OK;
        }
        // Before FMOD reads.
        void SetChannels(const std::uint32_t channels) noexcept { channels_ = channels; }

    private:
        static BlockSource* From(FMOD_SOUND* const sound)
        {
            void* data{};
            return reinterpret_cast<FMOD::Sound*>(sound)->getUserData(&data) == FMOD_OK ? static_cast<BlockSource*>(data)
                                                                                         : nullptr;
        }
        std::uint32_t channels_{1};
        // The frame FMOD reads next; only its thread that reads and seeks this sound uses it.
        std::uint64_t next_{};
        // The place asked for and not there yet; the Client thread that polls uses it.
        std::optional<std::uint64_t> requested_;
        // Declared last: its worker stops before the rest goes.
        PcmBlockStream stream_;
    };

    // The load stages of a PCM clip. A worker decodes the file, then (when a rate was set) another stretches it,
    // then Poll opens the native sound.
    struct DecodingStage
    {
        std::future<SourceResult> work;
    };
    struct StretchingStage
    {
        std::future<SourceResult> work;
        // The decoded source's duration, which is the clip's.
        std::uint64_t sourceDuration{};
    };
    // A block stream is opening and loading the start of the source.
    struct BufferingStage
    {
        std::unique_ptr<BlockSource> source;
    };
    // The native sound exists; a non-blocking one may still be opening.
    struct OpenedStage
    {
        std::uint64_t sourceDuration{};
        // What the sound reads from: the blocks (in this order, so the sound is released first), or pcm.
        std::unique_ptr<BlockSource> blocks;
        // Declared before the clip, so the sound is released before the memory it was opened from.
        SourcePcm pcm;
        std::unique_ptr<FmodAudioClip> clip;
    };
    struct FailedStage
    {
        std::string reason;
    };
    using LoadStage = std::variant<DecodingStage, StretchingStage, BufferingStage, OpenedStage, FailedStage>;

    // The public clip retains the decoded source for raw-memory streams.
    // FMOD owns only playback/mixing; it never parses this compressed file.
    class FmodPcmClip final : public IAudioClipBackend
    {
    public:
        FmodPcmClip(std::shared_ptr<FmodSystemLifetime> lifetime,
                    const std::filesystem::path& path, const AudioLoadMode mode)
            : system_(std::move(lifetime)), mode_(mode),
              path_(path),
              stage_(mode == AudioLoadMode::StreamAsyncBuffered
                         ? LoadStage{BufferingStage{std::make_unique<BlockSource>(path, system_.StreamBlockSeconds())}}
                         : LoadStage{StartDecoding()})
        {
        }
        ~FmodPcmClip() override
        {
            cancellation_.request_stop();
            ReleaseStage();
        }

        // Only the worker stage (decoding, then time stretch) can stop early. Once the native sound exists the
        // clip finishes opening as usual; a decoded result that Poll has not published yet is discarded.
        bool CancelLoading() noexcept override
        {
            if (cancellation_.stop_requested())
                return true;
            if (!IsWorking())
                return false;
            cancellation_.request_stop();
            if (std::holds_alternative<BufferingStage>(stage_))
                Fail(CancelledMessage);
            return true;
        }

        std::optional<std::string> PrepareTimeStretch(double rate) override
        {
            if (!std::isfinite(rate) || rate < 0.5 || rate > 2.0)
                return "Time-stretch rate must be 0.5..2.0.";
            const bool unpolled = std::holds_alternative<DecodingStage>(stage_) || std::holds_alternative<BufferingStage>(stage_);
            if (!unpolled)
                return "Time stretch must be configured before polling the clip.";
            stretchRate_ = rate;
            // The stretch works on the whole source.
            if (rate != 1.0)
                DecodeWhole();
            return std::nullopt;
        }

        // Advances the load one step when its work is done: publishes the decoded source, starts the time
        // stretch, then opens the native sound. Each stage runs on the Client thread that polls.
        AudioClipStatus Poll() override
        {
            if (system_.IsLive() && std::holds_alternative<BufferingStage>(stage_))
                AdvanceBuffering();
            else if (system_.IsLive() && IsWorking())
                AdvanceLoad();
            return ReachedState();
        }

        // Reads the stage the last Poll reached; a finished worker is not published here.
        std::variant<std::uint64_t, std::string> GetDurationMicroseconds() const override
        {
            if (auto reason = WhyNotOpen(ReachedState()))
                return std::move(*reason);
            // Neither loading nor failed: the sound is open.
            return std::get<OpenedStage>(stage_).sourceDuration;
        }

        std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> Play(const AudioPlaybackSettings& settings,
                                                IAudioBusBackend* bus) override
        {
            if (auto reason = WhyNotOpen(Poll()))
                return std::move(*reason);
            const OpenedStage& opened = std::get<OpenedStage>(stage_);
            if (settings.startPositionMicroseconds >= opened.sourceDuration)
                return "Source position is past the clip end.";
            const auto duration = opened.clip->GetDurationMicroseconds();
            if (const auto* const failed = std::get_if<std::string>(&duration))
                return *failed;
            const std::uint64_t physicalDuration = std::get<std::uint64_t>(duration);
            // A physical duration of zero leaves no place to play: no voice and no reason, as before.
            if (physicalDuration == 0)
                return std::string{};
            auto mapped = settings;
            mapped.startPositionMicroseconds = std::min(static_cast<std::uint64_t>(settings.startPositionMicroseconds / stretchRate_), physicalDuration - 1);
            auto voice = opened.clip->Play(mapped, bus);
            if (std::holds_alternative<std::string>(voice) || stretchRate_ == 1.0)
                return voice;
            return std::make_unique<StretchedVoice>(std::get<std::unique_ptr<IAudioVoiceBackend>>(std::move(voice)),
                                                    stretchRate_, opened.sourceDuration, physicalDuration);
        }

    private:
        // Nothing once the native sound is open.
        [[nodiscard]] static std::optional<std::string> WhyNotOpen(AudioClipStatus status)
        {
            if (std::string* const reason = std::get_if<std::string>(&status))
                return std::move(*reason);
            if (std::get<AudioClipLoadState>(status) == AudioClipLoadState::Loading)
                return "The PCM source is still loading.";
            return std::nullopt;
        }

        [[nodiscard]] DecodingStage StartDecoding()
        {
            return {std::async(IsAsync(mode_) ? std::launch::async : std::launch::deferred,
                               [path = path_, stop = cancellation_.get_token()] { return ReadSource(path, stop); })};
        }

        // Leaves the blocks for decoding the whole source.
        void DecodeWhole()
        {
            if (!std::holds_alternative<BufferingStage>(stage_))
                return;
            ReleaseStage();
            stage_ = StartDecoding();
        }

        // Large PCM and the thread that loads it go on the release thread. The native sound goes first, here.
        void ReleaseStage()
        {
            if (OpenedStage* const opened = std::get_if<OpenedStage>(&stage_))
            {
                opened->clip.reset();
                if (opened->blocks != nullptr)
                    RecordUnderruns(opened->blocks->Stream().Underruns());
                system_.Release(std::move(opened->blocks));
                system_.Release(std::move(opened->pcm.samples));
            }
            else if (BufferingStage* const buffering = std::get_if<BufferingStage>(&stage_))
                system_.Release(std::move(buffering->source));
        }

        // The player heard silence there.
        void RecordUnderruns(const std::uint64_t count) const
        {
            if (count > 0)
                system_.Record("a streamed sound ran out of samples " + std::to_string(count) + " times");
        }

        void Fail(std::string reason)
        {
            ReleaseStage();
            stage_ = FailedStage{std::move(reason)};
        }

        // A worker is loading, decoding or stretching the source.
        [[nodiscard]] bool IsWorking() const noexcept
        {
            return std::holds_alternative<DecodingStage>(stage_) || std::holds_alternative<StretchingStage>(stage_) ||
                   std::holds_alternative<BufferingStage>(stage_);
        }

        // Call only while decoding or stretching.
        [[nodiscard]] std::future<SourceResult>& Work()
        {
            if (DecodingStage* const decoding = std::get_if<DecodingStage>(&stage_))
                return decoding->work;
            return std::get<StretchingStage>(stage_).work;
        }

        // The state Poll last reached, without advancing: Loading until the native sound exists.
        [[nodiscard]] AudioClipStatus ReachedState() const
        {
            if (const FailedStage* const failed = std::get_if<FailedStage>(&stage_))
                return failed->reason;
            if (!system_.IsLive())
                return std::string("The PCM clip no longer belongs to a live audio system.");
            const OpenedStage* const opened = std::get_if<OpenedStage>(&stage_);
            if (opened == nullptr)
                return AudioClipLoadState::Loading;
            return opened->clip->OpenState();
        }

        // Opens the native sound once the start of the source is in the blocks. A codec that cannot be read in blocks is
        // decoded whole.
        void AdvanceBuffering()
        {
            PcmBlockStream& stream = std::get<BufferingStage>(stage_).source->Stream();
            const auto state = stream.Current();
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
            if (format == nullptr || !stream.Available(0))
                return;
            if (auto reason = OpenBlocks(*format))
                Fail(std::move(*reason));
        }

        // Why the native sound could not be opened, or nothing.
        [[nodiscard]] std::optional<std::string> OpenBlocks(const PcmFormat& format)
        {
            if (!IsSupportedFormat(format.channels, format.rate))
                return "PCM source has an invalid or changing format.";
            const std::uint64_t bytes = format.frames * format.channels * sizeof(float);
            if (bytes > std::numeric_limits<unsigned int>::max())
                return "PCM source exceeds the backend's byte-length range.";
            OpenedStage opened{static_cast<std::uint64_t>(std::llround(
                                   static_cast<long double>(format.frames) * MicrosecondsPerSecond / format.rate)),
                               std::move(std::get<BufferingStage>(stage_).source), {}, nullptr};
            opened.blocks->SetChannels(format.channels);
            FMOD_CREATESOUNDEXINFO info{};
            info.cbsize = sizeof(info);
            info.length = static_cast<unsigned int>(bytes);
            info.numchannels = static_cast<int>(format.channels);
            info.defaultfrequency = static_cast<int>(format.rate);
            info.format = FMOD_SOUND_FORMAT_PCMFLOAT;
            info.decodebuffersize = NativeBufferFrames;
            info.pcmreadcallback = &BlockSource::ReadPcm;
            info.pcmsetposcallback = &BlockSource::SetPosition;
            info.userdata = opened.blocks.get();
            FMOD::Sound* sound{};
            const auto result = system_.Native().createSound(
                nullptr, FMOD_OPENUSER | FMOD_CREATESTREAM | FMOD_NONBLOCKING, &info, &sound);
            if (result != FMOD_OK || !sound)
                return std::string("FMOD block source creation failed: ") + FMOD_ErrorString(result);
            FmodHandle<FMOD::Sound> owned(sound, system_);
            opened.clip = std::make_unique<FmodAudioClip>(std::move(owned), opened.blocks.get());
            stage_ = std::move(opened);
            return std::nullopt;
        }

        // Takes the worker's result once it is ready. A failure becomes FailedStage, which ReachedState reports.
        void AdvanceLoad()
        {
            std::future<SourceResult>& work = Work();
            if (work.wait_for(std::chrono::seconds{0}) == std::future_status::timeout)
                return;
            if (cancellation_.stop_requested())
            {
                // The stopped worker returned no PCM, or finished (or failed) just before the request; nothing is
                // published. The future is ready, so releasing it neither waits nor rethrows a failure it may hold.
                stage_ = FailedStage{CancelledMessage};
                return;
            }
            try
            {
                auto result = work.get();
                if (std::holds_alternative<SourceCancelled>(result))
                {
                    // Only CancelLoading and the destructor stop a worker; either way nothing is published.
                    stage_ = FailedStage{CancelledMessage};
                    return;
                }
                if (std::string* const failed = std::get_if<std::string>(&result))
                {
                    stage_ = FailedStage{std::move(*failed)};
                    return;
                }
                SourcePcm pcm = std::get<SourcePcm>(std::move(result));
                if (const StretchingStage* const stretching = std::get_if<StretchingStage>(&stage_))
                {
                    Open(std::move(pcm), stretching->sourceDuration);
                    return;
                }
                // The decoded source comes first: its duration is the clip's, and a stretch starts from it.
                const auto sourceDuration = static_cast<std::uint64_t>(std::llround(
                    static_cast<long double>(pcm.samples.size() / pcm.channels) * MicrosecondsPerSecond / pcm.rate));
                if (stretchRate_ == 1.0)
                {
                    Open(std::move(pcm), sourceDuration);
                    return;
                }
                const std::uint64_t stretchedFrames = TimeStretchedFrames(pcm.samples.size() / pcm.channels, stretchRate_);
                if (stretchedFrames > MaxSourceSamples / pcm.channels)
                {
                    stage_ = FailedStage{"Time-stretched PCM exceeds the backend byte-length range."};
                    return;
                }
                StartTimeStretch(std::move(pcm), sourceDuration);
            }
            // A source too large for memory fails this clip, as one too long for the backend does.
            // style-allow(catch): a worker's end, out of memory only
            catch (const std::bad_alloc& exception)
            {
                stage_ = FailedStage{exception.what()};
            }
        }

        // Opens the native sound, or fails the clip with why it does not open.
        void Open(SourcePcm source, const std::uint64_t sourceDuration)
        {
            if (std::optional<std::string> failed = OpenPcm(std::move(source), sourceDuration))
                stage_ = FailedStage{std::move(*failed)};
        }

        // Hands the decoded source to a worker that stretches it; Poll takes its result as it took the decoding's.
        void StartTimeStretch(SourcePcm source, const std::uint64_t sourceDuration)
        {
            stage_ = StretchingStage{
                std::async(std::launch::async,
                    [pcm = std::move(source), rate = stretchRate_, stop = cancellation_.get_token()]() mutable
                        -> SourceResult {
                        BackgroundWork work("stretch sound");
                        auto stretched = TimeStretchPcm(pcm.samples, pcm.channels, pcm.rate, rate, stop);
                        if (!stretched)
                        {
                            work.Cancelled();
                            return SourceCancelled{};
                        }
                        pcm.samples = std::move(*stretched);
                        return std::move(pcm); // A captured copy is not moved implicitly.
                    }),
                sourceDuration};
        }

        [[nodiscard]] std::optional<std::string> OpenPcm(SourcePcm source, const std::uint64_t sourceDuration)
        {
            OpenedStage opened{sourceDuration, nullptr, std::move(source), nullptr};
            const SourcePcm& pcm = opened.pcm;
            FMOD_CREATESOUNDEXINFO info{};
            info.cbsize = sizeof(info);
            info.length = static_cast<unsigned int>(pcm.samples.size() * sizeof(float));
            info.numchannels = static_cast<int>(pcm.channels);
            info.defaultfrequency = static_cast<int>(pcm.rate);
            info.format = FMOD_SOUND_FORMAT_PCMFLOAT;
            const bool sample = mode_ == AudioLoadMode::Sample || mode_ == AudioLoadMode::SampleAsync;
            const FMOD_MODE flags = FMOD_OPENMEMORY | FMOD_OPENRAW |
                                    (sample ? FMOD_CREATESAMPLE : FMOD_CREATESTREAM) |
                                    (IsAsync(mode_) ? FMOD_NONBLOCKING : 0);
            FMOD::Sound* sound{};
            const auto result = system_.Native().createSound(
                reinterpret_cast<const char*>(pcm.samples.data()), flags, &info, &sound);
            // This clip made every parameter from a decoded source of a supported format and length.
            if (result == FMOD_ERR_INVALID_PARAM)
                FailContract("FMOD refused the parameters of a PCM source.");
            if (result != FMOD_OK || !sound)
                return std::string("FMOD PCM source creation failed: ") + FMOD_ErrorString(result);
            // The handle releases the sound if allocating its wrapper fails.
            FmodHandle<FMOD::Sound> owned(sound, system_);
            opened.clip = std::make_unique<FmodAudioClip>(std::move(owned));
            // Moving the samples' vector keeps the buffer the sound was opened from.
            stage_ = std::move(opened);
            return std::nullopt;
        }

        // Frames FMOD asks the blocks for at once; it keeps two of these ahead of the mixer.
        static constexpr unsigned int NativeBufferFrames = 8192;

        FmodSystemGeneration system_;
        AudioLoadMode mode_;
        // Stopped by CancelLoading or the destructor; once stop_requested, nothing more is published.
        std::stop_source cancellation_;
        double stretchRate_{1.0};
        std::filesystem::path path_;
        // Advanced only by Poll on the Client thread. Declared after cancellation_, whose token the first
        // worker takes.
        LoadStage stage_;
    };
}

std::variant<std::unique_ptr<IAudioClipBackend>, std::string> CreateFmodPcmClip(
    FmodAudioBackend& backend, const std::filesystem::path& path,
    const AudioLoadMode mode)
{
    auto result = std::make_unique<FmodPcmClip>(backend.Lifetime(), path, mode);
    if (!IsAsync(mode))
    {
        auto status = result->Poll();
        if (std::string* const reason = std::get_if<std::string>(&status))
            return std::move(*reason);
    }
    return result;
}

} // namespace PhantomCore

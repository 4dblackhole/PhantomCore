#include "FmodPcmClip.h"
#include "FmodAudioClip.h"
#include "Decode/AudioPcmDecoder.h"
#include "Processing/TimeStretch.h"
#include "System/BackgroundWork.h"
#include <cmath>
#include <algorithm>

#include <fmod_errors.h>
#include <chrono>
#include <future>
#include <limits>
#include <optional>
#include <stdexcept>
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
    // no access). Those are expected outcomes, so they are values and not exceptions; data that does not decode
    // still throws and fails the clip.
    using SourceResult = std::variant<SourcePcm, SourceCancelled, std::string>;
    constexpr const char* CancelledMessage = "PCM source loading was cancelled.";
    constexpr long double MicrosecondsPerSecond = 1'000'000;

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

    SourceResult ReadSource(const std::filesystem::path& path, const std::stop_token stop)
    {
        BackgroundWork work("read sound");
        SourcePcm pcm;
        std::optional<std::string> unopened = TryDecodeAudioPcm(path, stop, [&](const std::uint32_t channels,
                                                                                 const std::uint32_t rate,
                                                                                 const std::span<const float> samples)
        {
            if (!IsValidBlock(pcm, channels, rate, samples.size()))
                throw std::runtime_error("PCM source has an invalid or changing format.");
            pcm.channels = channels;
            pcm.rate = rate;
            constexpr auto maxSamples = std::numeric_limits<unsigned int>::max() / sizeof(float);
            if (samples.size() > maxSamples - pcm.samples.size())
                throw std::runtime_error("PCM source exceeds the backend's byte-length range.");
            pcm.samples.insert(pcm.samples.end(), samples.begin(), samples.end());
        });
        if (unopened)
            return std::move(*unopened);
        if (stop.stop_requested())
        {
            work.Cancelled();
            return SourceCancelled{};
        }
        if (pcm.samples.empty())
            throw std::runtime_error("PCM source contains no audio frames.");
        return pcm;
    }

    bool IsAsync(const AudioLoadMode mode)
    {
        return mode == AudioLoadMode::StreamAsync || mode == AudioLoadMode::StreamAsyncAccurate ||
               mode == AudioLoadMode::SampleAsync;
    }

    class StretchedVoice final : public IAudioVoiceBackend
    {
    public:
        StretchedVoice(std::unique_ptr<IAudioVoiceBackend> voice, double rate, std::uint64_t duration, std::uint64_t physicalDuration)
            : voice_(std::move(voice)), rate_(rate), duration_(duration), physicalDuration_(physicalDuration) {}
        AudioPreparationState PreparationState(std::string &e) override { return voice_->PreparationState(e); }
        bool IsPlaying() const noexcept override { return voice_->IsPlaying(); }
        bool Restart(const AudioPlaybackSettings &settings, IAudioBusBackend *bus, std::string &error) override
        {
            if (settings.startPositionMicroseconds >= duration_) { error = "Source position is past the clip end."; return false; }
            auto mapped = settings;
            mapped.startPositionMicroseconds = std::min(static_cast<std::uint64_t>(settings.startPositionMicroseconds / rate_), physicalDuration_ - 1);
            return voice_->Restart(mapped, bus, error);
        }
        bool Stop(std::string &e) override { return voice_->Stop(e); }
        bool SetPaused(bool v, std::string &e) override { return voice_->SetPaused(v, e); }
        bool SetVolume(float v, std::string &e) override { return voice_->SetVolume(v, e); }
        bool SetPitch(float v, std::string &e) override { return voice_->SetPitch(v, e); }
        bool SetDelay(std::uint64_t a, std::optional<std::uint64_t> b, std::string &e) override { return voice_->SetDelay(a, b, e); }
    private:
        std::unique_ptr<IAudioVoiceBackend> voice_;
        double rate_;
        std::uint64_t duration_, physicalDuration_;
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
    // The native sound exists; a non-blocking one may still be opening.
    struct OpenedStage
    {
        std::uint64_t sourceDuration{};
        // Declared before the clip, so the sound is released before the memory it was opened from.
        SourcePcm pcm;
        std::unique_ptr<FmodAudioClip> clip;
    };
    struct FailedStage
    {
        std::string reason;
    };
    using LoadStage = std::variant<DecodingStage, StretchingStage, OpenedStage, FailedStage>;

    // The public clip retains the decoded source for raw-memory streams.
    // FMOD owns only playback/mixing; it never parses this compressed file.
    class FmodPcmClip final : public IAudioClipBackend
    {
    public:
        FmodPcmClip(std::shared_ptr<FmodSystemLifetime> lifetime,
                    const std::filesystem::path& path, const AudioLoadMode mode)
            : system_(std::move(lifetime)), mode_(mode),
              stage_(DecodingStage{std::async(IsAsync(mode) ? std::launch::async : std::launch::deferred,
                                              [path, stop = cancellation_.get_token()] { return ReadSource(path, stop); })})
        {
        }
        ~FmodPcmClip() override { cancellation_.request_stop(); }

        // Only the worker stage (decoding, then time stretch) can stop early. Once the native sound exists the
        // clip finishes opening as usual; a decoded result that Poll has not published yet is discarded.
        bool CancelLoading() noexcept override
        {
            if (cancellation_.stop_requested())
                return true;
            if (!IsWorking())
                return false;
            cancellation_.request_stop();
            return true;
        }

        bool PrepareTimeStretch(double rate, std::string &error) override
        {
            if (!std::isfinite(rate) || rate < 0.5 || rate > 2.0)
            { error = "Time-stretch rate must be 0.5..2.0."; return false; }
            if (!std::holds_alternative<DecodingStage>(stage_))
            { error = "Time stretch must be configured before polling the clip."; return false; }
            stretchRate_ = rate;
            error.clear();
            return true;
        }

        // Advances the load one step when its work is done: publishes the decoded source, starts the time
        // stretch, then opens the native sound. Each stage runs on the Client thread that polls.
        AudioClipLoadState Poll(std::string& error) override
        {
            if (IsWorking() && system_.IsLive())
                AdvanceLoad();
            return ReachedState(error);
        }

        // Reads the stage the last Poll reached; a finished worker is not published here.
        std::optional<std::uint64_t> GetDurationMicroseconds(std::string& error) const override
        {
            const auto state = ReachedState(error);
            if (state == AudioClipLoadState::Loading)
            {
                error = "The PCM source is still loading.";
                return std::nullopt;
            }
            if (state == AudioClipLoadState::Failed) return std::nullopt;
            error.clear();
            // Neither loading nor failed: the sound is open.
            return std::get<OpenedStage>(stage_).sourceDuration;
        }

        std::unique_ptr<IAudioVoiceBackend> Play(const AudioPlaybackSettings& settings,
                                                IAudioBusBackend* bus, std::string& error) override
        {
            const auto state = Poll(error);
            if (state == AudioClipLoadState::Loading)
                error = "The PCM source is still loading.";
            if (state != AudioClipLoadState::Ready && state != AudioClipLoadState::Playing)
                return nullptr;
            const OpenedStage& opened = std::get<OpenedStage>(stage_);
            if (settings.startPositionMicroseconds >= opened.sourceDuration)
            { error = "Source position is past the clip end."; return nullptr; }
            const std::optional<std::uint64_t> physicalDuration = opened.clip->GetDurationMicroseconds(error);
            if (!physicalDuration || *physicalDuration == 0) return nullptr;
            auto mapped = settings;
            mapped.startPositionMicroseconds = std::min(static_cast<std::uint64_t>(settings.startPositionMicroseconds / stretchRate_), *physicalDuration - 1);
            auto voice = opened.clip->Play(mapped, bus, error);
            if (!voice || stretchRate_ == 1.0) return voice;
            return std::make_unique<StretchedVoice>(std::move(voice), stretchRate_, opened.sourceDuration, *physicalDuration);
        }

    private:
        // A worker is decoding or stretching the source.
        [[nodiscard]] bool IsWorking() const noexcept
        {
            return std::holds_alternative<DecodingStage>(stage_) || std::holds_alternative<StretchingStage>(stage_);
        }

        // Call only while IsWorking.
        [[nodiscard]] std::future<SourceResult>& Work()
        {
            if (DecodingStage* const decoding = std::get_if<DecodingStage>(&stage_))
                return decoding->work;
            return std::get<StretchingStage>(stage_).work;
        }

        // The state Poll last reached, without advancing: Loading until the native sound exists.
        [[nodiscard]] AudioClipLoadState ReachedState(std::string& error) const
        {
            if (const FailedStage* const failed = std::get_if<FailedStage>(&stage_))
            {
                error = failed->reason;
                return AudioClipLoadState::Failed;
            }
            if (!system_.IsLive())
            {
                error = "The PCM clip no longer belongs to a live audio system.";
                return AudioClipLoadState::Failed;
            }
            const OpenedStage* const opened = std::get_if<OpenedStage>(&stage_);
            if (opened == nullptr)
            {
                error.clear();
                return AudioClipLoadState::Loading;
            }
            return opened->clip->OpenState(error);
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
                if (std::string* const unopened = std::get_if<std::string>(&result))
                {
                    stage_ = FailedStage{std::move(*unopened)};
                    return;
                }
                SourcePcm pcm = std::get<SourcePcm>(std::move(result));
                if (const StretchingStage* const stretching = std::get_if<StretchingStage>(&stage_))
                {
                    OpenPcm(std::move(pcm), stretching->sourceDuration);
                    return;
                }
                // The decoded source comes first: its duration is the clip's, and a stretch starts from it.
                const auto sourceDuration = static_cast<std::uint64_t>(std::llround(
                    static_cast<long double>(pcm.samples.size() / pcm.channels) * MicrosecondsPerSecond / pcm.rate));
                if (stretchRate_ != 1.0)
                {
                    StartTimeStretch(std::move(pcm), sourceDuration);
                    return;
                }
                OpenPcm(std::move(pcm), sourceDuration);
            }
            catch (const std::exception& exception)
            {
                stage_ = FailedStage{exception.what()};
            }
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

        void OpenPcm(SourcePcm source, const std::uint64_t sourceDuration)
        {
            OpenedStage opened{sourceDuration, std::move(source), nullptr};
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
            if (result != FMOD_OK || !sound)
                throw std::runtime_error(std::string("FMOD PCM source creation failed: ") +
                                         FMOD_ErrorString(result));
            // The handle releases the sound if allocating its wrapper fails.
            FmodHandle<FMOD::Sound> owned(sound, system_);
            opened.clip = std::make_unique<FmodAudioClip>(std::move(owned));
            // Moving the samples' vector keeps the buffer the sound was opened from.
            stage_ = std::move(opened);
        }

        FmodSystemGeneration system_;
        AudioLoadMode mode_;
        // Stopped by CancelLoading or the destructor; once stop_requested, nothing more is published.
        std::stop_source cancellation_;
        double stretchRate_{1.0};
        // Advanced only by Poll on the Client thread. Declared after cancellation_, whose token the first
        // worker takes.
        LoadStage stage_;
    };
}

std::unique_ptr<IAudioClipBackend> CreateFmodPcmClip(
    FmodAudioBackend& backend, const std::filesystem::path& path,
    const AudioLoadMode mode, std::string& error)
{
    try
    {
        auto result = std::make_unique<FmodPcmClip>(backend.Lifetime(), path, mode);
        if (!IsAsync(mode) && result->Poll(error) == AudioClipLoadState::Failed)
            return nullptr;
        error.clear();
        return result;
    }
    catch (const std::exception& exception)
    {
        error = exception.what();
        return nullptr;
    }
}

} // namespace PhantomCore

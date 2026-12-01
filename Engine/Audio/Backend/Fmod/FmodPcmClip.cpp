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

    // The public clip retains the decoded source for raw-memory streams.
    // FMOD owns only playback/mixing; it never parses this compressed file.
    class FmodPcmClip final : public IAudioClipBackend
    {
    public:
        FmodPcmClip(std::shared_ptr<FmodSystemLifetime> lifetime,
                    const std::filesystem::path& path, const AudioLoadMode mode)
            : system_(std::move(lifetime)), mode_(mode),
              pending_(std::async(IsAsync(mode) ? std::launch::async : std::launch::deferred,
                                  [path, stop = cancellation_.get_token()] { return ReadSource(path, stop); }))
        {
        }
        ~FmodPcmClip() override { cancellation_.request_stop(); }

        // Only the worker stage (decoding, then time stretch) can stop early. Once the native sound exists the
        // clip finishes opening as usual; a decoded result that Poll has not published yet is discarded.
        bool CancelLoading() noexcept override
        {
            if (cancelled_)
                return true;
            if (clip_ || !failure_.empty())
                return false;
            cancelled_ = true;
            cancellation_.request_stop();
            return true;
        }

        bool PrepareTimeStretch(double rate, std::string &error) override
        {
            if (!std::isfinite(rate) || rate < 0.5 || rate > 2.0)
            { error = "Time-stretch rate must be 0.5..2.0."; return false; }
            if (clip_ || converting_ || !failure_.empty())
            { error = "Time stretch must be configured before polling the clip."; return false; }
            stretchRate_ = rate;
            error.clear();
            return true;
        }

        // Advances the load one step when its work is done: publishes the decoded source, starts the time
        // stretch, then opens the native sound. Each stage runs on the Client thread that polls.
        AudioClipLoadState Poll(std::string& error) override
        {
            const bool awaitingWorker = !clip_ && failure_.empty();
            if (awaitingWorker && system_.IsLive())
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
            return sourceDuration_;
        }

        std::unique_ptr<IAudioVoiceBackend> Play(const AudioPlaybackSettings& settings,
                                                IAudioBusBackend* bus, std::string& error) override
        {
            const auto state = Poll(error);
            if (state == AudioClipLoadState::Loading)
                error = "The PCM source is still loading.";
            if (state != AudioClipLoadState::Ready && state != AudioClipLoadState::Playing)
                return nullptr;
            if (settings.startPositionMicroseconds >= sourceDuration_)
            { error = "Source position is past the clip end."; return nullptr; }
            const std::optional<std::uint64_t> physicalDuration = clip_->GetDurationMicroseconds(error);
            if (!physicalDuration || *physicalDuration == 0) return nullptr;
            auto mapped = settings;
            mapped.startPositionMicroseconds = std::min(static_cast<std::uint64_t>(settings.startPositionMicroseconds / stretchRate_), *physicalDuration - 1);
            auto voice = clip_->Play(mapped, bus, error);
            if (!voice || stretchRate_ == 1.0) return voice;
            return std::make_unique<StretchedVoice>(std::move(voice), stretchRate_, sourceDuration_, *physicalDuration);
        }

    private:
        // The state Poll last reached, without advancing: Loading until the native sound exists.
        [[nodiscard]] AudioClipLoadState ReachedState(std::string& error) const
        {
            if (!failure_.empty())
            {
                error = failure_;
                return AudioClipLoadState::Failed;
            }
            if (!system_.IsLive())
            {
                error = "The PCM clip no longer belongs to a live audio system.";
                return AudioClipLoadState::Failed;
            }
            if (!clip_)
            {
                error.clear();
                return AudioClipLoadState::Loading;
            }
            return clip_->OpenState(error);
        }

        // Takes the worker's result once it is ready. A failure is kept in failure_, which ReachedState reports.
        void AdvanceLoad()
        {
            if (pending_.wait_for(std::chrono::seconds{0}) == std::future_status::timeout)
                return;
            if (cancelled_)
            {
                DiscardCancelledWork();
                return;
            }
            try
            {
                auto result = pending_.get();
                if (std::holds_alternative<SourceCancelled>(result))
                {
                    // Only CancelLoading and the destructor stop a worker; either way nothing is published.
                    failure_ = CancelledMessage;
                    return;
                }
                if (std::string* const unopened = std::get_if<std::string>(&result))
                {
                    failure_ = std::move(*unopened);
                    return;
                }
                pcm_ = std::get<SourcePcm>(std::move(result));
                // The decoded source comes first: its duration is the clip's, and a stretch starts from it.
                if (!converting_)
                {
                    sourceDuration_ = static_cast<std::uint64_t>(std::llround(
                        static_cast<long double>(pcm_.samples.size() / pcm_.channels) * 1'000'000 / pcm_.rate));
                    if (stretchRate_ != 1.0)
                    {
                        StartTimeStretch();
                        return;
                    }
                }
                OpenPcm();
            }
            catch (const std::exception& exception)
            {
                failure_ = exception.what();
            }
        }

        // The stopped worker returned no PCM, or finished (or failed) just before the request; nothing is published.
        // The future is ready, so releasing it neither waits nor rethrows a failure it may hold.
        void DiscardCancelledWork()
        {
            pending_ = {};
            pcm_ = {};
            failure_ = CancelledMessage;
        }

        // Hands the decoded source to a worker that stretches it; its result arrives through pending_ again.
        void StartTimeStretch()
        {
            converting_ = true;
            pending_ = std::async(std::launch::async,
                [pcm = std::move(pcm_), rate = stretchRate_, stop = cancellation_.get_token()]() mutable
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
                });
        }

        void OpenPcm()
        {
            FMOD_CREATESOUNDEXINFO info{};
            info.cbsize = sizeof(info);
            info.length = static_cast<unsigned int>(pcm_.samples.size() * sizeof(float));
            info.numchannels = static_cast<int>(pcm_.channels);
            info.defaultfrequency = static_cast<int>(pcm_.rate);
            info.format = FMOD_SOUND_FORMAT_PCMFLOAT;
            const bool sample = mode_ == AudioLoadMode::Sample || mode_ == AudioLoadMode::SampleAsync;
            const FMOD_MODE flags = FMOD_OPENMEMORY | FMOD_OPENRAW |
                                    (sample ? FMOD_CREATESAMPLE : FMOD_CREATESTREAM) |
                                    (IsAsync(mode_) ? FMOD_NONBLOCKING : 0);
            FMOD::Sound* sound{};
            const auto result = system_.Native().createSound(
                reinterpret_cast<const char*>(pcm_.samples.data()), flags, &info, &sound);
            if (result != FMOD_OK || !sound)
                throw std::runtime_error(std::string("FMOD PCM source creation failed: ") +
                                         FMOD_ErrorString(result));
            // The handle releases the sound if allocating its wrapper fails.
            FmodHandle<FMOD::Sound> owned(sound, system_);
            clip_ = std::make_unique<FmodAudioClip>(std::move(owned));
        }

        FmodSystemGeneration system_;
        AudioLoadMode mode_;
        std::stop_source cancellation_;
        bool cancelled_{};
        double stretchRate_{1.0};
        // The load stages, advanced only by Poll on the Client thread.
        bool converting_{};
        std::uint64_t sourceDuration_{};
        std::future<SourceResult> pending_;
        SourcePcm pcm_;
        std::unique_ptr<FmodAudioClip> clip_;
        std::string failure_;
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

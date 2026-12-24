#include "Backend/Mixer/MixerAudioBackend.h"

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
    // The code a channel reports when the mixer refused a call on a live voice; the only refusal is a full queue.
    constexpr int RefusedCode = 1;

    // A whole decoded source in memory.
    class MemorySource final : public IMixerSource
    {
    public:
        explicit MemorySource(DecodedPcm pcm) : pcm_(std::move(pcm)), frames_(pcm_.samples.size() / pcm_.channels) {}

        [[nodiscard]] std::uint32_t Channels() const noexcept override { return pcm_.channels; }
        [[nodiscard]] std::uint32_t SampleRate() const noexcept override { return pcm_.rate; }
        [[nodiscard]] std::uint64_t Frames() const noexcept override { return frames_; }
        [[nodiscard]] std::span<const float> Read(const std::uint64_t frame, const std::size_t frames,
                                                  std::span<float>) noexcept override
        {
            const std::uint64_t first = std::min(frame, frames_);
            const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(frames, frames_ - first));
            return std::span<const float>(pcm_.samples).subspan(static_cast<std::size_t>(first) * pcm_.channels,
                                                               count * pcm_.channels);
        }

    private:
        DecodedPcm pcm_;
        std::uint64_t frames_;
    };

    [[nodiscard]] MixerVoiceStart StartOf(IMixerSource& source, const AudioPlaybackSettings& settings,
                                          const IAudioBusBackend* const bus) noexcept
    {
        const auto frame = static_cast<std::uint64_t>(std::llround(
            static_cast<long double>(settings.startPositionMicroseconds) * source.SampleRate() / MicrosecondsPerSecond));
        MixerVoiceStart start;
        start.source = &source;
        start.bus = MixerBusIdOf(bus);
        start.volume = settings.volume;
        start.pitch = settings.pitch;
        start.paused = settings.startPaused;
        start.startClock = settings.startDspClock;
        start.endClock = settings.endDspClock;
        // A place that rounds up to the end plays the last frame.
        start.startFrame = std::min(frame, source.Frames() - 1);
        return start;
    }

    // One mixer voice, as SampleChannelRing holds it. A default handle holds no voice. A voice that ended is not a
    // failure: nothing is left to control.
    class MixerChannel final
    {
    public:
        MixerChannel() = default;
        MixerChannel(std::weak_ptr<MixerCore> core, const MixerVoiceId voice, const bool paused)
            : core_(std::move(core)), voice_(voice), held_(true), paused_(paused)
        {
        }

        [[nodiscard]] bool IsPlaying() const noexcept
        {
            const std::shared_ptr<MixerCore> core = Live();
            return core != nullptr;
        }
        [[nodiscard]] bool IsPaused() const noexcept { return paused_ && IsPlaying(); }

        [[nodiscard]] SampleChannelResult Stop() noexcept
        {
            if (const std::shared_ptr<MixerCore> core = Live())
                core->Mixer().StopVoice(voice_);
            held_ = false;
            return {};
        }
        [[nodiscard]] SampleChannelResult SetPaused(const bool paused) noexcept
        {
            const std::shared_ptr<MixerCore> core = Live();
            if (core == nullptr)
                return {};
            if (core->Mixer().SetVoicePaused(voice_, paused))
                return {RefusedCode};
            paused_ = paused;
            return {};
        }
        [[nodiscard]] SampleChannelResult SetVolume(const float volume) noexcept
        {
            const std::shared_ptr<MixerCore> core = Live();
            const bool refused = core != nullptr && core->Mixer().SetVoiceVolume(voice_, volume).has_value();
            return refused ? SampleChannelResult{RefusedCode} : SampleChannelResult{};
        }
        [[nodiscard]] SampleChannelResult SetPitch(const float pitch) noexcept
        {
            const std::shared_ptr<MixerCore> core = Live();
            const bool refused = core != nullptr && core->Mixer().SetVoicePitch(voice_, pitch).has_value();
            return refused ? SampleChannelResult{RefusedCode} : SampleChannelResult{};
        }
        [[nodiscard]] std::optional<std::string> SetDelay(const std::uint64_t startClock,
                                                          const std::optional<std::uint64_t> endClock)
        {
            const std::shared_ptr<MixerCore> core = Live();
            return core != nullptr ? core->Mixer().SetVoiceDelay(voice_, startClock, endClock) : std::nullopt;
        }
        // Starts the voice over where `start` says, in place. False when the voice has ended: start a new one.
        [[nodiscard]] std::variant<bool, std::string> RestartInPlace(const MixerVoiceStart& start)
        {
            const std::shared_ptr<MixerCore> core = Live();
            if (core == nullptr)
                return false;
            std::variant<MixerVoiceId, std::string> restarted = core->Restart(voice_, start);
            if (std::string* const refused = std::get_if<std::string>(&restarted))
                return std::move(*refused);
            voice_ = std::get<MixerVoiceId>(restarted);
            paused_ = start.paused;
            return true;
        }

    private:
        // The core while this handle's voice is still the mixer's; null otherwise.
        [[nodiscard]] std::shared_ptr<MixerCore> Live() const noexcept
        {
            if (!held_)
                return nullptr;
            std::shared_ptr<MixerCore> core = core_.lock();
            const bool live = core != nullptr && core->Mixer().IsVoiceLive(voice_);
            return live ? core : nullptr;
        }

        // Observed: the backend owns the core.
        std::weak_ptr<MixerCore> core_;
        MixerVoiceId voice_;
        bool held_{};
        bool paused_{};
    };
    static_assert(SampleChannel<MixerChannel>);

    [[nodiscard]] std::optional<std::string> ReasonOf(const std::optional<int> error)
    {
        return error ? std::optional<std::string>(RefusedMessage) : std::nullopt;
    }

    // What a clip's voices start from: the core to play on and the source to read.
    struct VoiceOrigin
    {
        std::weak_ptr<MixerCore> core;
        // Shared with the clip and the core's playing list: a voice can be restarted after the clip let go of it.
        std::shared_ptr<IMixerSource> source;

        [[nodiscard]] std::variant<MixerChannel, std::string> Start(const AudioPlaybackSettings& settings,
                                                                    const IAudioBusBackend* const bus) const
        {
            const std::shared_ptr<MixerCore> live = core.lock();
            if (live == nullptr)
                return std::string(MixerBackendGoneMessage);
            std::variant<MixerVoiceId, std::string> started = live->Start(source, StartOf(*source, settings, bus));
            if (std::string* const reason = std::get_if<std::string>(&started))
                return std::move(*reason);
            return MixerChannel(core, std::get<MixerVoiceId>(started), settings.startPaused);
        }
    };

    // A sample's voice: a restart starts another mixer voice and the earlier one's tail goes on (SampleChannelRing).
    class MixerSampleVoice final : public IAudioVoiceBackend
    {
    public:
        MixerSampleVoice(VoiceOrigin origin, MixerChannel first) : origin_(std::move(origin)), channels_(first) {}

        [[nodiscard]] bool IsPlaying() const noexcept override { return channels_.IsPlaying(); }
        [[nodiscard]] std::size_t SoundingChannels() const noexcept override { return channels_.SoundingCount(); }
        [[nodiscard]] std::optional<std::string> Restart(const AudioPlaybackSettings& settings,
                                                         IAudioBusBackend* const bus) override
        {
            std::variant<MixerChannel, std::string> started = origin_.Start(settings, bus);
            if (std::string* const reason = std::get_if<std::string>(&started))
                return std::move(*reason);
            MixerChannel channel = std::get<MixerChannel>(started);
            const std::optional<int> refused = channels_.Start(channel);
            if (refused)
                static_cast<void>(channel.Stop());
            return ReasonOf(refused);
        }
        [[nodiscard]] std::optional<std::string> Stop() override { return ReasonOf(channels_.Stop()); }
        [[nodiscard]] std::optional<std::string> SetPaused(const bool paused) override
        {
            return ReasonOf(channels_.SetPaused(paused));
        }
        [[nodiscard]] std::optional<std::string> SetVolume(const float volume) override
        {
            return ReasonOf(channels_.SetVolume(volume));
        }
        [[nodiscard]] std::optional<std::string> SetPitch(const float pitch) override
        {
            return ReasonOf(channels_.SetPitch(pitch));
        }
        [[nodiscard]] std::optional<std::string> SetDelay(const std::uint64_t startDspClock,
                                                          const std::optional<std::uint64_t> endDspClock) override
        {
            return channels_.Newest().SetDelay(startDspClock, endDspClock);
        }

    private:
        VoiceOrigin origin_;
        SampleChannelRing<MixerChannel> channels_;
    };

    // A stream's voice: one mixer voice, and a restart moves it (the earlier place is cut).
    class MixerStreamVoice final : public IAudioVoiceBackend
    {
    public:
        MixerStreamVoice(VoiceOrigin origin, MixerChannel channel) : origin_(std::move(origin)), channel_(channel) {}
        ~MixerStreamVoice() override { static_cast<void>(channel_.Stop()); }
        MixerStreamVoice(const MixerStreamVoice&) = delete;
        MixerStreamVoice& operator=(const MixerStreamVoice&) = delete;

        [[nodiscard]] bool IsPlaying() const noexcept override { return channel_.IsPlaying(); }
        [[nodiscard]] std::optional<std::string> Restart(const AudioPlaybackSettings& settings,
                                                         IAudioBusBackend* const bus) override
        {
            std::variant<bool, std::string> moved = channel_.RestartInPlace(StartOf(*origin_.source, settings, bus));
            if (std::string* const reason = std::get_if<std::string>(&moved))
                return std::move(*reason);
            if (std::get<bool>(moved))
                return std::nullopt;
            std::variant<MixerChannel, std::string> started = origin_.Start(settings, bus);
            if (std::string* const reason = std::get_if<std::string>(&started))
                return std::move(*reason);
            channel_ = std::get<MixerChannel>(started);
            return std::nullopt;
        }
        [[nodiscard]] std::optional<std::string> Stop() override { return ReasonOf(channel_.Stop().error); }
        [[nodiscard]] std::optional<std::string> SetPaused(const bool paused) override
        {
            return ReasonOf(channel_.SetPaused(paused).error);
        }
        [[nodiscard]] std::optional<std::string> SetVolume(const float volume) override
        {
            return ReasonOf(channel_.SetVolume(volume).error);
        }
        [[nodiscard]] std::optional<std::string> SetPitch(const float pitch) override
        {
            return ReasonOf(channel_.SetPitch(pitch).error);
        }
        [[nodiscard]] std::optional<std::string> SetDelay(const std::uint64_t startDspClock,
                                                          const std::optional<std::uint64_t> endDspClock) override
        {
            return channel_.SetDelay(startDspClock, endDspClock);
        }

    private:
        VoiceOrigin origin_;
        MixerChannel channel_;
    };

    struct LoadingStage
    {
        PcmSourceLoad load;
    };
    struct ReadyStage
    {
        // Shared with the voices and the core's playing list: the mixer thread reads it until each voice's end is
        // collected.
        std::shared_ptr<MemorySource> source;
        std::uint64_t sourceDuration{};
    };
    struct FailedStage
    {
        std::string reason;
    };

    // A clip decoded whole into memory, whatever the load mode. The mode decides when the caller is let go (async or
    // not) and how a voice restarts (sample or stream).
    class MixerAudioClip final : public IAudioClipBackend
    {
    public:
        MixerAudioClip(std::weak_ptr<MixerCore> core, const std::filesystem::path& path, const AudioLoadMode mode)
            : core_(std::move(core)), mode_(mode),
              stage_(LoadingStage{PcmSourceLoad(path, IsAsyncLoadMode(mode), MaxSourceSamples, stretchRate_,
                                                cancellation_.get_token())})
        {
        }
        // Releasing a clip stops its sounds. A worker still loading is stopped and waited for.
        ~MixerAudioClip() override
        {
            cancellation_.request_stop();
            const ReadyStage* const ready = std::get_if<ReadyStage>(&stage_);
            const std::shared_ptr<MixerCore> core = core_.lock();
            if (ready != nullptr && core != nullptr)
                core->StopSource(*ready->source);
        }
        MixerAudioClip(const MixerAudioClip&) = delete;
        MixerAudioClip& operator=(const MixerAudioClip&) = delete;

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
            if (!core_.expired() && std::holds_alternative<LoadingStage>(stage_))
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
                PcmDurationMicroseconds(ready.source->Frames(), ready.source->SampleRate());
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
            if (core_.expired())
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
            if (loaded == nullptr)
                return;
            const std::uint64_t sourceDuration = loaded->sourceDurationMicroseconds;
            stage_ = ReadyStage{std::make_shared<MemorySource>(std::move(loaded->pcm)), sourceDuration};
        }
        [[nodiscard]] std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> Start(
            const ReadyStage& ready, const AudioPlaybackSettings& settings, const IAudioBusBackend* const bus) const
        {
            VoiceOrigin origin{core_, ready.source};
            std::variant<MixerChannel, std::string> started = origin.Start(settings, bus);
            if (std::string* const reason = std::get_if<std::string>(&started))
                return std::move(*reason);
            const bool sample = mode_ == AudioLoadMode::Sample || mode_ == AudioLoadMode::SampleAsync;
            if (sample)
                return std::make_unique<MixerSampleVoice>(std::move(origin), std::get<MixerChannel>(started));
            return std::make_unique<MixerStreamVoice>(std::move(origin), std::get<MixerChannel>(started));
        }

        // Observed: the backend owns the core and can shut down before the Client lets go of the clip.
        std::weak_ptr<MixerCore> core_;
        AudioLoadMode mode_;
        // Stopped by CancelLoading or the destructor; once stop_requested, nothing more is published.
        std::stop_source cancellation_;
        double stretchRate_{1.0};
        // Advanced only by Poll on the Client thread. Declared after cancellation_, whose token the load takes.
        std::variant<LoadingStage, ReadyStage, FailedStage> stage_;
    };
}

std::variant<std::unique_ptr<IAudioClipBackend>, std::string> CreateMixerAudioClipBackend(
    IAudioBackend& backend, const std::filesystem::path& path, const AudioLoadMode loadMode)
{
    // The two factories are given to AudioSystem as a pair, so the backend is the mixer's.
    auto clip = std::make_unique<MixerAudioClip>(static_cast<MixerAudioBackend&>(backend).Core(), path, loadMode);
    if (!IsAsyncLoadMode(loadMode))
    {
        AudioClipStatus status = clip->Poll();
        if (std::string* const reason = std::get_if<std::string>(&status))
            return std::move(*reason);
    }
    return clip;
}
} // namespace PhantomCore

#include "Backend/Mixer/MixerAudioBackend.h"

#include "Decode/PcmBlockStream.h"
#include "Decode/PcmSourceLoad.h"
#include "Mixer/PcmSupply.h"
#include "Mixer/PcmWindow.h"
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
            return Start(StartOf(*source, settings, bus));
        }
        [[nodiscard]] std::variant<MixerChannel, std::string> Start(const MixerVoiceStart& start) const
        {
            const std::shared_ptr<MixerCore> live = core.lock();
            if (live == nullptr)
                return std::string(MixerBackendGoneMessage);
            std::variant<MixerVoiceId, std::string> started = live->Start(source, start);
            if (std::string* const reason = std::get_if<std::string>(&started))
                return std::move(*reason);
            return MixerChannel(core, std::get<MixerVoiceId>(started), start.paused);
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

    // The one voice of a clip that is read in blocks. A start or restart waits, cut from the sound before it, until its
    // place is in the window; PreparationState then sends it to the mixer. What is set meanwhile goes with it.
    class MixerBlockVoice final : public IAudioVoiceBackend
    {
    public:
        MixerBlockVoice(std::weak_ptr<MixerCore> core, std::shared_ptr<PcmWindow> window)
            : origin_{std::move(core), window}, window_(std::move(window))
        {
        }
        ~MixerBlockVoice() override { static_cast<void>(MixerBlockVoice::Stop()); }
        MixerBlockVoice(const MixerBlockVoice&) = delete;
        MixerBlockVoice& operator=(const MixerBlockVoice&) = delete;

        [[nodiscard]] AudioPreparationStatus PreparationState() override
        {
            if (failed_)
                return *failed_;
            if (!waiting_)
                return AudioPreparationState::Ready;
            if (std::optional<std::string> reason = WhyNeverReady())
                return Fail(std::move(*reason));
            if (!window_->IsAimThere())
                return AudioPreparationState::Loading;
            if (std::optional<std::string> refused = Send())
                return Fail(std::move(*refused));
            return AudioPreparationState::Ready;
        }
        [[nodiscard]] bool IsPlaying() const noexcept override { return waiting_ || channel_.IsPlaying(); }
        [[nodiscard]] std::optional<std::string> Restart(const AudioPlaybackSettings& settings,
                                                         IAudioBusBackend* const bus) override
        {
            if (settings.startPositionMicroseconds >= PcmDurationMicroseconds(window_->Frames(), window_->SampleRate()))
                return std::string(PastEndMessage);
            if (const std::shared_ptr<MixerCore> core = origin_.core.lock())
                Silence(*core);
            failed_.reset();
            waiting_ = StartOf(*window_, settings, bus);
            ticket_ = window_->Aim(waiting_->startFrame);
            // A place the window holds already starts now.
            AudioPreparationStatus state = PreparationState();
            if (std::string* const reason = std::get_if<std::string>(&state))
                return std::move(*reason);
            return std::nullopt;
        }
        [[nodiscard]] std::optional<std::string> Stop() override
        {
            waiting_.reset();
            return ReasonOf(channel_.Stop().error);
        }
        [[nodiscard]] std::optional<std::string> SetPaused(const bool paused) override
        {
            if (!waiting_)
                return ReasonOf(channel_.SetPaused(paused).error);
            waiting_->paused = paused;
            return std::nullopt;
        }
        [[nodiscard]] std::optional<std::string> SetVolume(const float volume) override
        {
            if (!waiting_)
                return ReasonOf(channel_.SetVolume(volume).error);
            waiting_->volume = volume;
            return std::nullopt;
        }
        [[nodiscard]] std::optional<std::string> SetPitch(const float pitch) override
        {
            if (!waiting_)
                return ReasonOf(channel_.SetPitch(pitch).error);
            waiting_->pitch = pitch;
            return std::nullopt;
        }
        [[nodiscard]] std::optional<std::string> SetDelay(const std::uint64_t startDspClock,
                                                          const std::optional<std::uint64_t> endDspClock) override
        {
            if (!waiting_)
                return channel_.SetDelay(startDspClock, endDspClock);
            waiting_->startClock = startDspClock;
            waiting_->endClock = endDspClock;
            return std::nullopt;
        }

    private:
        [[nodiscard]] AudioPreparationStatus Fail(std::string reason)
        {
            waiting_.reset();
            failed_ = std::move(reason);
            return *failed_;
        }
        [[nodiscard]] std::optional<std::string> WhyNeverReady() const
        {
            if (origin_.core.expired())
                return std::string(MixerBackendGoneMessage);
            if (window_->Ticket() != ticket_)
                return "Another voice of the clip started.";
            return window_->WhyClosed();
        }
        // The window follows one place. This voice keeps its mixer voice, so a restart needs no free one; another voice
        // of the clip ends.
        void Silence(MixerCore& core)
        {
            if (channel_.IsPlaying())
                static_cast<void>(channel_.SetPaused(true));
            else
                core.StopSource(*window_);
        }
        [[nodiscard]] std::optional<std::string> Send()
        {
            std::variant<bool, std::string> moved = channel_.RestartInPlace(*waiting_);
            if (std::string* const reason = std::get_if<std::string>(&moved))
                return std::move(*reason);
            if (!std::get<bool>(moved))
            {
                std::variant<MixerChannel, std::string> started = origin_.Start(*waiting_);
                if (std::string* const reason = std::get_if<std::string>(&started))
                    return std::move(*reason);
                channel_ = std::get<MixerChannel>(started);
            }
            window_->Started();
            waiting_.reset();
            return std::nullopt;
        }

        VoiceOrigin origin_;
        // Shared with the clip and the core's playing list, as origin_.source, which it is.
        std::shared_ptr<PcmWindow> window_;
        MixerChannel channel_;
        // The start that waits for its place; empty while none does.
        std::optional<MixerVoiceStart> waiting_;
        // The window's number for that start: another voice's Aim changes it.
        std::uint64_t ticket_{};
        std::optional<std::string> failed_;
    };

    // Workers decode the whole file and (when a rate was set) stretch it.
    struct LoadingStage
    {
        PcmSourceLoad load;
    };
    // The start of the file is decoded into blocks, then copied to the window.
    struct BufferingStage
    {
        // The stream until its first block is there, then the supply that owns it.
        std::unique_ptr<PcmBlockStream> stream;
        // Shared with the voices and the core's playing list: the mixer thread reads it until each voice's end is
        // collected.
        std::shared_ptr<PcmWindow> window;
        std::unique_ptr<PcmSupply> supply;
    };
    struct ReadyStage
    {
        // Shared with the voices and the core's playing list: the mixer thread reads it until each voice's end is
        // collected.
        std::shared_ptr<MemorySource> source;
        std::uint64_t sourceDuration{};
    };
    // Voices play from the window, which the supply keeps filled.
    struct StreamingStage
    {
        std::shared_ptr<PcmWindow> window; // As BufferingStage::window.
        std::unique_ptr<PcmSupply> supply;
        std::uint64_t sourceDuration{};
    };
    struct FailedStage
    {
        std::string reason;
    };

    // A clip decoded whole into memory, or read in blocks (StreamAsyncBuffered, unless the file cannot be read so or is
    // stretched). The mode decides when the caller is let go (async or not) and how a voice restarts (sample or stream).
    class MixerAudioClip final : public IAudioClipBackend
    {
    public:
        MixerAudioClip(std::weak_ptr<MixerCore> core, const std::filesystem::path& path, const AudioLoadMode mode)
            : core_(std::move(core)), mode_(mode), path_(path), stage_(FirstStage())
        {
        }
        // Releasing a clip stops its sounds. A worker still decoding the whole file is stopped and waited for; a file
        // read in blocks and large PCM go on the release thread.
        ~MixerAudioClip() override
        {
            cancellation_.request_stop();
            ReleaseStage();
        }
        MixerAudioClip(const MixerAudioClip&) = delete;
        MixerAudioClip& operator=(const MixerAudioClip&) = delete;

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
            // Neither loading nor failed: one of the two that play.
            const StreamingStage* const streaming = std::get_if<StreamingStage>(&stage_);
            return streaming != nullptr ? streaming->sourceDuration : std::get<ReadyStage>(stage_).sourceDuration;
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
            if (const StreamingStage* const streaming = std::get_if<StreamingStage>(&stage_))
                return PlayFromBlocks(*streaming, settings, bus);
            const ReadyStage& ready = std::get<ReadyStage>(stage_);
            if (settings.startPositionMicroseconds >= ready.sourceDuration)
                return PastEndMessage;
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
        using Stage = std::variant<LoadingStage, BufferingStage, ReadyStage, StreamingStage, FailedStage>;

        [[nodiscard]] Stage FirstStage() const
        {
            const std::shared_ptr<MixerCore> core = core_.lock();
            if (mode_ != AudioLoadMode::StreamAsyncBuffered || core == nullptr)
                return StartDecoding();
            return BufferingStage{std::make_unique<PcmBlockStream>(path_, core->StreamBlockSeconds()), nullptr, nullptr};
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

        // Stops the stage's sounds and hands what takes long to let go of to the release thread. Without a backend it
        // goes with the stage.
        void ReleaseStage()
        {
            const std::shared_ptr<MixerCore> core = core_.lock();
            if (core == nullptr)
                return;
            if (ReadyStage* const ready = std::get_if<ReadyStage>(&stage_))
            {
                core->StopSource(*ready->source);
                // While a voice sounds the core lets go of it last.
                core->Release(std::move(ready->source));
            }
            else if (BufferingStage* const buffering = std::get_if<BufferingStage>(&stage_))
            {
                core->Release(std::move(buffering->stream));
                core->Release(std::move(buffering->supply));
            }
            else if (StreamingStage* const streaming = std::get_if<StreamingStage>(&stage_))
            {
                core->StopSource(*streaming->window);
                if (const std::uint64_t gaps = streaming->window->Gaps(); gaps != 0)
                    core->Record("a streamed sound ran out of samples " + std::to_string(gaps) + " times");
                core->Release(std::move(streaming->supply));
            }
        }

        // One step towards playing from blocks: once the first block is decoded, the window is made and filled from its
        // start, so the usual play from there starts at once.
        void AdvanceBuffering()
        {
            BufferingStage& buffering = std::get<BufferingStage>(stage_);
            if (buffering.window != nullptr)
            {
                if (std::optional<std::string> failed = buffering.window->WhyClosed())
                    Fail(std::move(*failed));
                else if (buffering.window->IsAimThere())
                    StartStreaming();
                return;
            }
            const PcmBlockStream::State state = buffering.stream->Current();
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
            if (format == nullptr || !buffering.stream->Available(0))
                return;
            if (!IsSupportedPcmFormat(format->channels, format->rate))
            {
                Fail("PCM source has an invalid or changing format.");
                return;
            }
            buffering.window = std::make_shared<PcmWindow>(*format);
            buffering.window->Aim(0);
            buffering.supply = std::make_unique<PcmSupply>(std::move(buffering.stream), buffering.window);
        }
        void StartStreaming()
        {
            BufferingStage buffering = std::move(std::get<BufferingStage>(stage_));
            if (const std::shared_ptr<MixerCore> core = core_.lock())
                core->AddWindow(buffering.window);
            const std::uint64_t duration =
                PcmDurationMicroseconds(buffering.window->Frames(), buffering.window->SampleRate());
            stage_ = StreamingStage{std::move(buffering.window), std::move(buffering.supply), duration};
        }
        [[nodiscard]] std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> PlayFromBlocks(
            const StreamingStage& streaming, const AudioPlaybackSettings& settings, IAudioBusBackend* const bus) const
        {
            auto voice = std::make_unique<MixerBlockVoice>(core_, streaming.window);
            if (std::optional<std::string> failed = voice->Restart(settings, bus))
                return std::move(*failed);
            return voice;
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
            return IsWorking() ? AudioClipLoadState::Loading : AudioClipLoadState::Ready;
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
        std::filesystem::path path_;
        // Advanced only by Poll on the Client thread. Declared after cancellation_, whose token the load takes.
        Stage stage_;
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

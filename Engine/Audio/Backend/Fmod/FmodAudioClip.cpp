#include "FmodAudioClip.h"
#include "Backend/Fmod/FmodError.h"

#include "FmodAudioBus.h"
#include "FmodPcmClip.h"
#include "System/SampleChannelRing.h"

#include <fmod_errors.h>

#include <filesystem>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <utility>


namespace PhantomCore
{
namespace
{
    FMOD_RESULT SoundTiming(FMOD::Sound* sound, unsigned int& frames, float& frequency)
    {
        auto result = sound->getLength(&frames, FMOD_TIMEUNIT_PCM);
        if (result == FMOD_OK)
            result = sound->getDefaults(&frequency, nullptr);
        if (result != FMOD_OK)
            return result;
        const bool validRate = std::isfinite(frequency) && frequency > 0;
        if (!validRate || frames == std::numeric_limits<unsigned int>::max())
            return FMOD_ERR_FORMAT;
        return FMOD_OK;
    }

    FMOD_RESULT SetSourcePosition(FMOD::Channel* channel, const std::uint64_t microseconds)
    {
        if (microseconds == 0)
            return channel->setPosition(0, FMOD_TIMEUNIT_PCM);
        FMOD::Sound* sound = nullptr;
        auto result = channel->getCurrentSound(&sound);
        if (result != FMOD_OK || !sound)
            return result != FMOD_OK ? result : FMOD_ERR_INVALID_HANDLE;
        unsigned int frames = 0;
        float frequency = 0;
        result = SoundTiming(sound, frames, frequency);
        if (result != FMOD_OK)
            return result;
        long double position = std::round(static_cast<long double>(microseconds) * frequency / 1'000'000);
        if (position >= frames)
        {
            const auto duration = std::round(static_cast<long double>(frames) * 1'000'000 / frequency);
            if (frames == 0 || static_cast<long double>(microseconds) >= duration)
                return FMOD_ERR_INVALID_POSITION;
            position = frames - 1; // A valid end-adjacent time rounds to the last sample.
        }
        return channel->setPosition(static_cast<unsigned int>(position), FMOD_TIMEUNIT_PCM);
    }

    // Whether a voice of this sound restarts on its ring's next channel: a sample does, a stream seeks its one.
    [[nodiscard]] bool IsSample(FMOD::Sound* const sound, const IFmodSeekSource* const seekSource) noexcept
    {
        FMOD_MODE mode{};
        if (seekSource != nullptr || sound->getMode(&mode) != FMOD_OK)
            return false;
        return (mode & FMOD_CREATESTREAM) == 0;
    }

    // A borrowed FMOD channel handle, the SampleChannel of a voice's SampleChannelRing. FMOD owns the channel and
    // releases it when it ends. Every call first checks the system generation, so a handle never reaches a released
    // system; the voice that owns the ring owns that generation and outlives the ring.
    class FmodChannel final
    {
    public:
        FmodChannel() = default;
        FmodChannel(const FmodSystemGeneration& system, FMOD::Channel* const channel) noexcept
            : system_(&system), channel_(channel)
        {
        }

        [[nodiscard]] bool IsPlaying() const noexcept
        {
            FMOD::Channel* const channel = Native();
            bool playing = false;
            return channel != nullptr && channel->isPlaying(&playing) == FMOD_OK && playing;
        }
        [[nodiscard]] bool IsPaused() const noexcept
        {
            FMOD::Channel* const channel = Native();
            bool paused = false;
            return channel != nullptr && channel->getPaused(&paused) == FMOD_OK && paused;
        }
        [[nodiscard]] SampleChannelResult Stop() noexcept
        {
            FMOD::Channel* const channel = Native();
            return channel != nullptr ? Result(channel->stop()) : Ended();
        }
        [[nodiscard]] SampleChannelResult SetPaused(const bool paused) noexcept
        {
            FMOD::Channel* const channel = Native();
            return channel != nullptr ? Result(channel->setPaused(paused)) : Ended();
        }
        [[nodiscard]] SampleChannelResult SetVolume(const float volume) noexcept
        {
            FMOD::Channel* const channel = Native();
            return channel != nullptr ? Result(channel->setVolume(volume)) : Ended();
        }
        [[nodiscard]] SampleChannelResult SetPitch(const float pitch) noexcept
        {
            FMOD::Channel* const channel = Native();
            return channel != nullptr ? Result(channel->setPitch(pitch)) : Ended();
        }

        // The channel while the system that made it lives; null for an empty handle or a released system.
        [[nodiscard]] FMOD::Channel* Native() const noexcept
        {
            return system_ != nullptr && system_->IsLive() ? channel_ : nullptr;
        }

    private:
        // Nothing is left to control on a channel that ended; that is not a failure.
        [[nodiscard]] static SampleChannelResult Ended() noexcept { return {}; }

        [[nodiscard]] static SampleChannelResult Result(const FMOD_RESULT result) noexcept
        {
            if (result == FMOD_OK)
                return {};
            // FMOD released the channel or gave it to another sound: nothing is left to control.
            if (result == FMOD_ERR_INVALID_HANDLE || result == FMOD_ERR_CHANNEL_STOLEN)
                return Ended();
            return {.error = static_cast<int>(result)};
        }

        // Borrowed from the voice that owns the ring holding this handle.
        const FmodSystemGeneration* system_{};
        // Borrowed from FMOD, which owns the channel.
        FMOD::Channel* channel_{};
    };
    static_assert(SampleChannel<FmodChannel>);

    class FmodAudioVoice final : public IAudioVoiceBackend
    {
    public:
        FmodAudioVoice(
            FmodSystemGeneration system,
            FMOD::Channel* const channel, FMOD::Sound* const sound, IFmodSeekSource* const seekSource) noexcept
            : system_(std::move(system)),
              channels_(FmodChannel(system_, channel)),
              sound_(sound),
              seekSource_(seekSource),
              sample_(IsSample(sound, seekSource))
        {
        }

        bool BeginSeek(std::uint64_t position, bool paused, std::string& error)
        {
            sourcePosition_ = position;
            pausedAfterSeek_ = paused;
            seekStage_ = SeekStage::AwaitSource;
            sourceReady_ = false;
            preparationError_.reset();
            auto status = PreparationState();
            std::string* const failure = std::get_if<std::string>(&status);
            if (failure != nullptr)
                error = std::move(*failure);
            return failure == nullptr;
        }

        AudioPreparationStatus PreparationState() override
        {
            if (preparationError_)
                return *preparationError_;
            if (!HasLiveSystem())
                return FailPreparation(FMOD_ERR_INVALID_HANDLE);
            if (sourceReady_ && seekStage_ == SeekStage::None)
                return AudioPreparationState::Ready;
            const AudioPreparationStatus ready{AudioPreparationState::Ready};
            auto state = SourceState();
            if (state != ready)
                return state;
            if (seekStage_ == SeekStage::AwaitSource)
            {
                if (seekSource_ != nullptr && !seekSource_->PrepareSeek(sourcePosition_))
                    return AudioPreparationState::Loading;
                const auto result = SetSourcePosition(Newest(), sourcePosition_);
                if (result == FMOD_ERR_NOTREADY)
                    return AudioPreparationState::Loading;
                if (result != FMOD_OK)
                    return FailPreparation(result);
                seekStage_ = SeekStage::AwaitSeek;
                state = SourceState();
                if (state != ready)
                    return state;
            }
            if (seekStage_ == SeekStage::AwaitSeek)
            {
                // Only the newest start, the one that seeks, was held paused; earlier tails follow SetPaused as ever.
                const SampleChannelResult resumed = channels_.Newest().SetPaused(pausedAfterSeek_);
                if (resumed.error)
                    return FailPreparation(static_cast<FMOD_RESULT>(*resumed.error));
                seekStage_ = SeekStage::None;
            }
            sourceReady_ = true;
            return AudioPreparationState::Ready;
        }

        [[nodiscard]] bool IsPlaying() const noexcept override
        {
            return channels_.IsPlaying();
        }

        [[nodiscard]] std::size_t SoundingChannels() const noexcept override
        {
            return channels_.SoundingCount();
        }

        [[nodiscard]] bool Restart(
            const AudioPlaybackSettings& settings,
            IAudioBusBackend* const bus,
            std::string& errorMessage) override
        {
            if (!HasLiveSystem())
            {
                return Apply(
                    "FMOD::Channel::setPosition",
                    FMOD_ERR_INVALID_HANDLE,
                    errorMessage);
            }

            FMOD::ChannelGroup* nativeBus = nullptr;
            if (bus != nullptr)
            {
                auto* const fmodBus = dynamic_cast<FmodAudioBus*>(bus);
                if (fmodBus == nullptr || !fmodBus->HasLiveSystem())
                {
                    errorMessage =
                        "The audio bus belongs to another backend or is invalid.";
                    return false;
                }
                nativeBus = fmodBus->NativeGroup();
            }
            else
            {
                const FMOD_RESULT masterResult =
                    system_.Native().getMasterChannelGroup(&nativeBus);
                if (masterResult != FMOD_OK)
                {
                    return Apply(
                        "FMOD::System::getMasterChannelGroup",
                        masterResult,
                        errorMessage);
                }
                if (nativeBus == nullptr)
                {
                    errorMessage =
                        "FMOD::System::getMasterChannelGroup returned no bus.";
                    return false;
                }
            }

            if (sample_)
            {
                const ChannelResult started = StartNextChannel(nativeBus, settings);
                if (started.result != FMOD_OK)
                    return Apply(started.operation, started.result, errorMessage);
                const bool begun = settings.startPositionMicroseconds != 0
                    ? BeginSeek(settings.startPositionMicroseconds, settings.startPaused, errorMessage)
                    : Apply("FMOD::Channel::setPaused", Newest()->setPaused(settings.startPaused), errorMessage);
                if (!begun)
                    AbandonNewest();
                return begun;
            }
            if (!ApplyChannelSettings(nativeBus, settings, errorMessage))
            {
                return false;
            }

            return BeginSeek(settings.startPositionMicroseconds, settings.startPaused, errorMessage);
        }

        [[nodiscard]] bool Stop(
            std::string& errorMessage) override
        {
            seekStage_ = SeekStage::None;
            const bool sounding = IsPlaying();
            return Apply("FMOD::Channel::stop", ChannelsResult(sounding, channels_.Stop()), errorMessage);
        }

        [[nodiscard]] bool SetPaused(
            const bool paused,
            std::string& errorMessage) override
        {
            const bool sounding = IsPlaying();
            if (seekStage_ != SeekStage::None)
            {
                pausedAfterSeek_ = paused;
                // A pending seek must never become audible before Ready: the newest start stays paused until then,
                // while an earlier sample tail takes the request.
                const std::optional<int> earlier = channels_.SetEarlierPaused(paused);
                const SampleChannelResult held = channels_.Newest().SetPaused(true);
                return Apply(
                    "FMOD::Channel::setPaused", ChannelsResult(sounding, earlier ? earlier : held.error), errorMessage);
            }
            return Apply(
                "FMOD::Channel::setPaused", ChannelsResult(sounding, channels_.SetPaused(paused)), errorMessage);
        }

        [[nodiscard]] bool SetVolume(
            const float volume,
            std::string& errorMessage) override
        {
            const bool sounding = IsPlaying();
            return Apply(
                "FMOD::Channel::setVolume", ChannelsResult(sounding, channels_.SetVolume(volume)), errorMessage);
        }

        [[nodiscard]] bool SetPitch(
            const float pitch,
            std::string& errorMessage) override
        {
            const bool sounding = IsPlaying();
            return Apply(
                "FMOD::Channel::setPitch", ChannelsResult(sounding, channels_.SetPitch(pitch)), errorMessage);
        }

        bool SetDelay(const std::uint64_t start, const std::optional<std::uint64_t> end, std::string& error) override
        {
            const std::uint64_t endClock = end.value_or(0);
            return Apply("FMOD::Channel::setDelay", HasLiveSystem()
                ? Newest()->setDelay(start, endClock, endClock != 0) : FMOD_ERR_INVALID_HANDLE, error);
        }

    private:
        enum class SeekStage { None, AwaitSource, AwaitSeek };

        // An FMOD call's result with the call's name; result FMOD_OK when nothing failed.
        struct ChannelResult
        {
            // A string literal: the FMOD call's name.
            const char* operation{""};
            FMOD_RESULT result{FMOD_OK};
        };

        // A sample's restart: starts the sound paused on a new channel with the settings and puts it in the ring's
        // next slot, which stops that slot's earlier start. Rewinding a channel instead was silent when the sound had
        // just ended in the mixer: every FMOD call succeeded and the next System::update released the channel.
        // A failure stops only the new channel. The caller seeks or unpauses it.
        [[nodiscard]] ChannelResult StartNextChannel(
            FMOD::ChannelGroup* const nativeBus, const AudioPlaybackSettings& settings)
        {
            FMOD::Channel* started = nullptr;
            const FMOD_RESULT played = system_.Native().playSound(sound_, nativeBus, true, &started);
            if (played != FMOD_OK || started == nullptr)
                return {"FMOD::System::playSound", played != FMOD_OK ? played : FMOD_ERR_INTERNAL};
            ChannelResult outcome = ConfigureStarted(*started, settings);
            if (outcome.result == FMOD_OK)
            {
                const std::optional<int> earlier = channels_.Start(FmodChannel(system_, started));
                if (earlier)
                    outcome = {"FMOD::Channel::stop", static_cast<FMOD_RESULT>(*earlier)};
            }
            if (outcome.result != FMOD_OK)
            {
                static_cast<void>(started->stop());
                return outcome;
            }
            seekStage_ = SeekStage::None;
            preparationError_.reset();
            return outcome;
        }

        // A sample restart that failed after its channel was started: stops that channel, which would otherwise wait
        // paused in the newest slot and sound later from the wrong place on a bus nobody keeps, and forgets its seek.
        // The earlier tail and the error message are kept.
        void AbandonNewest() noexcept
        {
            static_cast<void>(channels_.Newest().Stop());
            seekStage_ = SeekStage::None;
            preparationError_.reset();
        }

        // Applies volume, pitch and DSP delay to a channel playSound left paused; the first failure stops the rest.
        [[nodiscard]] static ChannelResult ConfigureStarted(
            FMOD::Channel& started, const AudioPlaybackSettings& settings)
        {
            FMOD_RESULT result = started.setVolume(settings.volume);
            if (result != FMOD_OK)
                return {"FMOD::Channel::setVolume", result};
            result = started.setPitch(settings.pitch);
            if (result != FMOD_OK)
                return {"FMOD::Channel::setPitch", result};
            const std::uint64_t endClock = settings.endDspClock.value_or(0);
            return {"FMOD::Channel::setDelay",
                    started.setDelay(settings.startDspClock.value_or(0), endClock, endClock != 0)};
        }

        // A ring call as one FMOD result: a live channel's refusal, else FMOD_ERR_INVALID_HANDLE when no channel was
        // sounding (a voice that has ended, as a call on its one ended channel always reported).
        [[nodiscard]] static FMOD_RESULT ChannelsResult(const bool sounding, const std::optional<int> error) noexcept
        {
            if (error)
                return static_cast<FMOD_RESULT>(*error);
            return sounding ? FMOD_OK : FMOD_ERR_INVALID_HANDLE;
        }

        // Pauses the stream's channel and applies bus, volume, pitch and DSP delay in this
        // order; the first FMOD failure stops the rest and fills the error.
        [[nodiscard]] bool ApplyChannelSettings(
            FMOD::ChannelGroup* const nativeBus,
            const AudioPlaybackSettings& settings,
            std::string& errorMessage)
        {
            FMOD::Channel* const channel = Newest();
            if (!Apply("FMOD::Channel::setPaused", channel->setPaused(true), errorMessage))
                return false;
            if (!Apply("FMOD::Channel::setChannelGroup", channel->setChannelGroup(nativeBus), errorMessage))
                return false;
            if (!Apply("FMOD::Channel::setVolume", channel->setVolume(settings.volume), errorMessage))
                return false;
            if (!Apply("FMOD::Channel::setPitch", channel->setPitch(settings.pitch), errorMessage))
                return false;
            const std::uint64_t endClock = settings.endDspClock.value_or(0);
            return Apply(
                "FMOD::Channel::setDelay",
                channel->setDelay(settings.startDspClock.value_or(0), endClock, endClock != 0),
                errorMessage);
        }

        AudioPreparationStatus FailPreparation(const FMOD_RESULT result)
        {
            preparationError_ = FmodDetail::MakeFmodError("FMOD voice preparation", result);
            return *preparationError_;
        }

        AudioPreparationStatus SourceState()
        {
            FMOD_OPENSTATE state{};
            const auto result = sound_->getOpenState(&state, nullptr, nullptr, nullptr);
            if (result != FMOD_OK || state == FMOD_OPENSTATE_ERROR)
                return FailPreparation(result != FMOD_OK ? result : FMOD_ERR_INTERNAL);
            return state == FMOD_OPENSTATE_READY || state == FMOD_OPENSTATE_PLAYING
                ? AudioPreparationState::Ready : AudioPreparationState::Loading;
        }

        // The newest start's channel; null once the system is gone.
        [[nodiscard]] FMOD::Channel* Newest() const noexcept
        {
            return channels_.Newest().Native();
        }

        [[nodiscard]] bool HasLiveSystem() const noexcept
        {
            return Newest() != nullptr;
        }

        [[nodiscard]] static bool Apply(
            const char* operation,
            const FMOD_RESULT result,
            std::string& errorMessage)
        {
            if (result != FMOD_OK)
            {
                errorMessage = FmodDetail::MakeFmodError(operation, result);
                return false;
            }
            errorMessage.clear();
            return true;
        }

        // Declared before channels_, whose handles borrow it, so it outlives them.
        FmodSystemGeneration system_;
        // Every channel this voice plays; destroying the voice stops them. A sample's restart starts on the ring's
        // next slot. A stream only ever has its first channel here, which its restart seeks.
        SampleChannelRing<FmodChannel> channels_;
        // Borrowed from the FmodAudioClip that played this voice. The public contract (AudioClip::Play) keeps that
        // clip alive until the voice is destroyed; AudioPlaybackManager holds the clip with each voice.
        FMOD::Sound* sound_{};
        // Borrowed from that clip's owner, as the sound is.
        IFmodSeekSource* seekSource_{};
        // Whether a restart starts the ring's next channel (a sample) or seeks the newest (a stream).
        bool sample_{};
        SeekStage seekStage_{};
        std::uint64_t sourcePosition_{};
        bool pausedAfterSeek_{};
        bool sourceReady_{};
        // Why preparing failed; empty while it has not.
        std::optional<std::string> preparationError_;
    };
}

FmodAudioClip::FmodAudioClip(FmodHandle<FMOD::Sound> sound, IFmodSeekSource* const seekSource) noexcept
    : sound_(std::move(sound)), seekSource_(seekSource)
{
}

std::unique_ptr<IAudioVoiceBackend> FmodAudioClip::Play(
    const AudioPlaybackSettings& settings,
    IAudioBusBackend* const bus,
    std::string& errorMessage)
{
    if (!sound_.IsLive())
    {
        errorMessage = "The FMOD sound is no longer valid.";
        return nullptr;
    }

    // Validate against the loaded source before playSound can initiate an
    // implicit async rewind. Invalid requests must not allocate a channel.
    if (settings.startPositionMicroseconds != 0)
    {
        const std::optional<std::uint64_t> duration = GetDurationMicroseconds(errorMessage);
        if (!duration)
            return nullptr;
        if (settings.startPositionMicroseconds >= *duration)
        {
            errorMessage = FmodDetail::MakeFmodError("FMOD source position", FMOD_ERR_INVALID_POSITION);
            return nullptr;
        }
    }

    FMOD::ChannelGroup* nativeBus = nullptr;
    if (bus != nullptr)
    {
        auto* const fmodBus = dynamic_cast<FmodAudioBus*>(bus);
        if (fmodBus == nullptr || !fmodBus->HasLiveSystem())
        {
            errorMessage =
                "The audio bus belongs to another backend or is invalid.";
            return nullptr;
        }
        nativeBus = fmodBus->NativeGroup();
    }

    FMOD::Channel* channel = nullptr;
    FMOD_RESULT result = sound_.System().Native().playSound(
        sound_.Get(),
        nativeBus,
        true,
        &channel);
    if (result != FMOD_OK || channel == nullptr)
    {
        errorMessage = FmodDetail::MakeFmodError("FMOD::System::playSound", result);
        return nullptr;
    }

    const auto failPlayback = [&](
        const char* operation,
        const FMOD_RESULT failure)
    {
        static_cast<void>(channel->stop());
        errorMessage = FmodDetail::MakeFmodError(operation, failure);
        return std::unique_ptr<IAudioVoiceBackend>{};
    };

    // A new voice already starts at zero. Avoid flushing an async stream
    // unless the caller explicitly requested another source position.
    result = channel->setVolume(settings.volume);
    if (result != FMOD_OK)
    {
        return failPlayback("FMOD::Channel::setVolume", result);
    }
    result = channel->setPitch(settings.pitch);
    if (result != FMOD_OK)
    {
        return failPlayback("FMOD::Channel::setPitch", result);
    }
    const std::uint64_t startClock = settings.startDspClock.value_or(0);
    const std::uint64_t endClock = settings.endDspClock.value_or(0);
    if (startClock != 0 || endClock != 0)
    {
        result = channel->setDelay(
            startClock,
            endClock,
            endClock != 0);
        if (result != FMOD_OK)
        {
            return failPlayback("FMOD::Channel::setDelay", result);
        }
    }
    auto voice = std::make_unique<FmodAudioVoice>(sound_.System(), channel, sound_.Get(), seekSource_);
    // The start of a source that is not all loaded is a place to load like any other.
    if (settings.startPositionMicroseconds != 0 || seekSource_ != nullptr)
    {
        if (!voice->BeginSeek(settings.startPositionMicroseconds, settings.startPaused, errorMessage))
        {
            static_cast<void>(channel->stop());
            return nullptr;
        }
        return voice;
    }
    result = channel->setPaused(settings.startPaused);
    if (result != FMOD_OK)
    {
        return failPlayback("FMOD::Channel::setPaused", result);
    }

    errorMessage.clear();
    return voice;
}

AudioClipStatus FmodAudioClip::Poll()
{
    return OpenState();
}

AudioClipStatus FmodAudioClip::OpenState() const
{
    if (!sound_.IsLive())
        return std::string("The audio clip no longer belongs to a live audio system.");
    FMOD_OPENSTATE state{};
    const auto result = sound_.Get()->getOpenState(&state, nullptr, nullptr, nullptr);
    if (result != FMOD_OK || state == FMOD_OPENSTATE_ERROR)
        return FmodDetail::MakeFmodError("FMOD::Sound::getOpenState", result);
    if (state == FMOD_OPENSTATE_READY)
        return AudioClipLoadState::Ready;
    if (state == FMOD_OPENSTATE_PLAYING)
        return AudioClipLoadState::Playing;
    return AudioClipLoadState::Loading;
}

std::optional<std::uint64_t> FmodAudioClip::GetDurationMicroseconds(std::string& error) const
{
    if (!sound_.IsLive())
    {
        error = "The audio clip no longer belongs to a live audio system.";
        return std::nullopt;
    }
    unsigned int frames = 0;
    float frequency = 0;
    const auto result = SoundTiming(sound_.Get(), frames, frequency);
    if (result != FMOD_OK)
    {
        error = FmodDetail::MakeFmodError("FMOD sound timing", result);
        return std::nullopt;
    }
    const long double microseconds = std::round(static_cast<long double>(frames) * 1'000'000 / frequency);
    if (microseconds >= static_cast<long double>(std::numeric_limits<std::uint64_t>::max()))
    {
        error = "The audio duration exceeds the microsecond range.";
        return std::nullopt;
    }
    error.clear();
    return static_cast<std::uint64_t>(microseconds);
}

std::unique_ptr<IAudioClipBackend> CreateFmodAudioClipBackend(
    IAudioBackend& backend,
    const std::filesystem::path& path,
    const AudioLoadMode loadMode,
    std::string& errorMessage)
{
    auto* fmodBackend = dynamic_cast<FmodAudioBackend*>(&backend);
    const bool hasSystem = fmodBackend != nullptr && fmodBackend->NativeSystem() != nullptr;
    if (!hasSystem || !fmodBackend->IsMixerInitialized() || fmodBackend->Lifetime() == nullptr)
    {
        errorMessage = "The FMOD backend is not initialized.";
        return nullptr;
    }

    return CreateFmodPcmClip(*fmodBackend, path, loadMode, errorMessage);
}

} // namespace PhantomCore

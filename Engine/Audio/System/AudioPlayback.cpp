#include "System/AudioPlayback.h"

#include <utility>


namespace PhantomCore
{
namespace
{
    void AcquireObject(
        const std::shared_ptr<std::atomic_size_t>& count) noexcept
    {
        if (count != nullptr)
        {
            count->fetch_add(1, std::memory_order_relaxed);
        }
    }

    void ReleaseObject(
        const std::shared_ptr<std::atomic_size_t>& count) noexcept
    {
        if (count != nullptr)
        {
            count->fetch_sub(1, std::memory_order_release);
        }
    }
}

// Only AudioClip::Play constructs it, from a backend object it checked, and it cannot be moved from, so
// implementation_ is never null while public calls can reach it.
AudioVoice::AudioVoice(
    AudioCreationKey<AudioClip>,
    std::unique_ptr<IAudioVoiceBackend> implementation,
    std::shared_ptr<std::atomic_size_t> liveObjectCount)
    : implementation_(std::move(implementation)),
      liveObjectCount_(std::move(liveObjectCount))
{
    AcquireObject(liveObjectCount_);
}

AudioVoice::~AudioVoice()
{
    implementation_.reset();
    ReleaseObject(liveObjectCount_);
}

bool AudioVoice::IsPlaying() const noexcept
{
    return implementation_->IsPlaying();
}

std::size_t AudioVoice::SoundingChannels() const noexcept
{
    return implementation_->SoundingChannels();
}

AudioPreparationStatus AudioVoice::PreparationState()
{
    return implementation_->PreparationState();
}

std::optional<std::string> AudioVoice::Restart(
    const AudioPlaybackSettings& settings,
    AudioBus* const bus)
{
    return implementation_->Restart(
        settings,
        bus != nullptr ? bus->implementation_.get() : nullptr);
}

std::optional<std::string> AudioVoice::Stop()
{
    return implementation_->Stop();
}

std::optional<std::string> AudioVoice::SetPaused(
    const bool paused)
{
    return implementation_->SetPaused(paused);
}

std::optional<std::string> AudioVoice::SetVolume(
    const float volume)
{
    return implementation_->SetVolume(volume);
}

std::optional<std::string> AudioVoice::SetPitch(
    const float pitch)
{
    return implementation_->SetPitch(pitch);
}

std::optional<std::string> AudioVoice::SetDelay(const std::uint64_t startDspClock,
    const std::optional<std::uint64_t> endDspClock)
{
    return implementation_->SetDelay(startDspClock, endDspClock);
}

// Only AudioBus::AddEffect constructs it, from a backend object it checked, and it cannot be moved from, so
// implementation_ is never null while public calls can reach it.
AudioEffect::AudioEffect(
    AudioCreationKey<AudioBus>,
    std::unique_ptr<IAudioEffectBackend> implementation,
    std::shared_ptr<std::atomic_size_t> liveObjectCount)
    : implementation_(std::move(implementation)),
      liveObjectCount_(std::move(liveObjectCount))
{
    AcquireObject(liveObjectCount_);
}

AudioEffect::~AudioEffect()
{
    implementation_.reset();
    ReleaseObject(liveObjectCount_);
}

bool AudioEffect::IsValid() const noexcept
{
    return implementation_ != nullptr;
}

AudioEffectType AudioEffect::Type() const noexcept
{
    return implementation_->Type();
}

std::optional<std::string> AudioEffect::SetBypass(
    const bool bypass)
{
    return implementation_->SetBypass(bypass);
}

std::optional<std::string> AudioEffect::SetParameter(
    const AudioEffectParameter parameter,
    const float value)
{
    return implementation_->SetParameter(parameter, value);
}

// Only AudioSystem::CreateBus constructs it, from a backend object it checked, and it cannot be moved from, so
// implementation_ is never null while public calls can reach it.
AudioBus::AudioBus(
    AudioCreationKey<AudioSystem>,
    std::unique_ptr<IAudioBusBackend> implementation,
    std::shared_ptr<std::atomic_size_t> liveObjectCount)
    : implementation_(std::move(implementation)),
      liveObjectCount_(std::move(liveObjectCount))
{
    AcquireObject(liveObjectCount_);
}

AudioBus::~AudioBus()
{
    implementation_.reset();
    ReleaseObject(liveObjectCount_);
}

bool AudioBus::IsValid() const noexcept
{
    return implementation_ != nullptr;
}

std::string_view AudioBus::Name() const noexcept
{
    return implementation_->Name();
}

std::optional<std::string> AudioBus::SetVolume(
    const float volume)
{
    return implementation_->SetVolume(volume);
}

std::optional<std::string> AudioBus::SetPitch(
    const float pitch)
{
    return implementation_->SetPitch(pitch);
}

std::optional<std::string> AudioBus::SetMuted(
    const bool muted)
{
    return implementation_->SetMuted(muted);
}

std::optional<std::string> AudioBus::AddFadePoint(
    const std::uint64_t dspClock,
    const float volume,
    const bool ramp)
{
    return implementation_->AddFadePoint(
        dspClock,
        volume,
        ramp);
}

std::optional<std::string> AudioBus::ClearFadePoints(
    const std::uint64_t beginDspClock,
    const std::uint64_t endDspClock)
{
    return implementation_->ClearFadePoints(
        beginDspClock,
        endDspClock);
}

std::variant<std::unique_ptr<AudioEffect>, std::string> AudioBus::AddEffect(
    const AudioEffectType type)
{

    auto effect = implementation_->AddEffect(type);
    if (auto* const failed = std::get_if<std::string>(&effect))
        return std::move(*failed);
    return std::make_unique<AudioEffect>(
        AudioCreationKey<AudioBus>{},
        std::get<std::unique_ptr<IAudioEffectBackend>>(std::move(effect)),
        liveObjectCount_);
}

} // namespace PhantomCore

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

bool AudioVoice::Restart(
    const AudioPlaybackSettings& settings,
    AudioBus* const bus,
    std::string& errorMessage)
{
    return implementation_->Restart(
        settings,
        bus != nullptr ? bus->implementation_.get() : nullptr,
        errorMessage);
}

bool AudioVoice::Stop(std::string& errorMessage)
{
    return implementation_->Stop(errorMessage);
}

bool AudioVoice::SetPaused(
    const bool paused,
    std::string& errorMessage)
{
    return implementation_->SetPaused(paused, errorMessage);
}

bool AudioVoice::SetVolume(
    const float volume,
    std::string& errorMessage)
{
    return implementation_->SetVolume(volume, errorMessage);
}

bool AudioVoice::SetPitch(
    const float pitch,
    std::string& errorMessage)
{
    return implementation_->SetPitch(pitch, errorMessage);
}

bool AudioVoice::SetDelay(const std::uint64_t startDspClock,
    const std::optional<std::uint64_t> endDspClock, std::string& errorMessage)
{
    return implementation_->SetDelay(startDspClock, endDspClock, errorMessage);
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

bool AudioEffect::SetBypass(
    const bool bypass,
    std::string& errorMessage)
{
    return implementation_->SetBypass(bypass, errorMessage);
}

bool AudioEffect::SetParameter(
    const AudioEffectParameter parameter,
    const float value,
    std::string& errorMessage)
{
    return implementation_->SetParameter(parameter, value, errorMessage);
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

bool AudioBus::SetVolume(
    const float volume,
    std::string& errorMessage)
{
    return implementation_->SetVolume(volume, errorMessage);
}

bool AudioBus::SetPitch(
    const float pitch,
    std::string& errorMessage)
{
    return implementation_->SetPitch(pitch, errorMessage);
}

bool AudioBus::SetMuted(
    const bool muted,
    std::string& errorMessage)
{
    return implementation_->SetMuted(muted, errorMessage);
}

bool AudioBus::AddFadePoint(
    const std::uint64_t dspClock,
    const float volume,
    const bool ramp,
    std::string& errorMessage)
{
    return implementation_->AddFadePoint(
        dspClock,
        volume,
        ramp,
        errorMessage);
}

bool AudioBus::ClearFadePoints(
    const std::uint64_t beginDspClock,
    const std::uint64_t endDspClock,
    std::string& errorMessage)
{
    return implementation_->ClearFadePoints(
        beginDspClock,
        endDspClock,
        errorMessage);
}

std::unique_ptr<AudioEffect> AudioBus::AddEffect(
    const AudioEffectType type,
    std::string& errorMessage)
{

    std::unique_ptr<IAudioEffectBackend> effect =
        implementation_->AddEffect(type, errorMessage);
    if (effect == nullptr)
    {
        return nullptr;
    }
    return std::make_unique<AudioEffect>(
        AudioCreationKey<AudioBus>{},
        std::move(effect),
        liveObjectCount_);
}

} // namespace PhantomCore

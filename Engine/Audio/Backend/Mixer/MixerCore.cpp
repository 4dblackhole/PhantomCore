#include "Backend/Mixer/MixerCore.h"

#include <utility>

namespace PhantomCore
{
MixerCore::MixerCore(const AudioMixerLimits& limits) : mixer_(limits), playing_(limits.voices)
{
}

std::variant<MixerVoiceId, std::string> MixerCore::Start(std::shared_ptr<IMixerSource> source, MixerVoiceStart start)
{
    start.source = source.get();
    std::variant<MixerVoiceId, std::string> started = mixer_.StartVoice(start);
    const MixerVoiceId* const voice = std::get_if<MixerVoiceId>(&started);
    // The slot's earlier voice has ended and was collected, or the mixer would not have given the slot out.
    if (voice != nullptr && voice->slot < playing_.size())
        playing_[voice->slot] = Playing{*voice, std::move(source)};
    return started;
}

std::variant<MixerVoiceId, std::string> MixerCore::Restart(const MixerVoiceId voice, MixerVoiceStart start)
{
    // A voice this core did not start is not live, and the mixer refuses it whatever source the start names.
    const bool known = voice.slot < playing_.size() && playing_[voice.slot].voice == voice;
    if (known)
        start.source = playing_[voice.slot].source.get();
    std::variant<MixerVoiceId, std::string> restarted = mixer_.RestartVoice(voice, start);
    const MixerVoiceId* const next = std::get_if<MixerVoiceId>(&restarted);
    if (known && next != nullptr)
        playing_[voice.slot].voice = *next;
    return restarted;
}

void MixerCore::StopSource(const IMixerSource& source)
{
    for (const Playing& playing : playing_)
    {
        if (playing.source.get() == &source)
            mixer_.StopVoice(playing.voice);
    }
}

void MixerCore::Collect()
{
    mixer_.Collect();
    for (Playing& playing : playing_)
    {
        if (playing.source != nullptr && !mixer_.IsVoiceLive(playing.voice))
            playing.source.reset();
    }
}

MixerBus::MixerBus(std::weak_ptr<MixerCore> core, std::string name, const MixerBusId id)
    : core_(std::move(core)), name_(std::move(name)), id_(id)
{
}

MixerBus::~MixerBus()
{
    if (const std::shared_ptr<MixerCore> core = core_.lock())
        core->Mixer().DestroyBus(id_);
}

std::string_view MixerBus::Name() const noexcept
{
    return name_;
}

std::optional<std::string> MixerBus::SetVolume(const float volume)
{
    const std::shared_ptr<MixerCore> core = core_.lock();
    return core != nullptr ? core->Mixer().SetBusVolume(id_, volume) : std::string(MixerBackendGoneMessage);
}

std::optional<std::string> MixerBus::SetPitch(const float pitch)
{
    const std::shared_ptr<MixerCore> core = core_.lock();
    return core != nullptr ? core->Mixer().SetBusPitch(id_, pitch) : std::string(MixerBackendGoneMessage);
}

std::optional<std::string> MixerBus::SetMuted(const bool muted)
{
    const std::shared_ptr<MixerCore> core = core_.lock();
    return core != nullptr ? core->Mixer().SetBusMuted(id_, muted) : std::string(MixerBackendGoneMessage);
}

std::optional<std::string> MixerBus::AddFadePoint(const std::uint64_t dspClock, const float volume, const bool ramp)
{
    const std::shared_ptr<MixerCore> core = core_.lock();
    return core != nullptr ? core->Mixer().AddBusFadePoint(id_, dspClock, volume, ramp)
                           : std::string(MixerBackendGoneMessage);
}

std::optional<std::string> MixerBus::ClearFadePoints(const std::uint64_t beginDspClock,
                                                     const std::uint64_t endDspClock)
{
    const std::shared_ptr<MixerCore> core = core_.lock();
    return core != nullptr ? core->Mixer().ClearBusFadePoints(id_, beginDspClock, endDspClock)
                           : std::string(MixerBackendGoneMessage);
}

std::variant<std::unique_ptr<IAudioEffectBackend>, std::string> MixerBus::AddEffect(const AudioEffectType type)
{
    static_cast<void>(type);
    return std::string("The mixer backend has no effects yet.");
}

MixerBusId MixerBusIdOf(const IAudioBusBackend* const bus) noexcept
{
    return bus != nullptr ? static_cast<const MixerBus*>(bus)->Id() : MixerBusId{};
}
} // namespace PhantomCore

#include "FmodAudioBus.h"
#include "Backend/Fmod/FmodError.h"

#include <fmod_dsp_effects.h>
#include <fmod_errors.h>

#include <algorithm>
#include <array>
#include <string>
#include <utility>


namespace PhantomCore
{
namespace
{
    // Each effect type with its FMOD DSP, and each parameter an effect takes with its FMOD parameter index. A pair
    // that is not here has no index (ParameterIndex gives -1).
    struct EffectEntry
    {
        AudioEffectType type;
        FMOD_DSP_TYPE dsp;
    };
    constexpr std::array<EffectEntry, 5> Effects{{
        {AudioEffectType::LowPass, FMOD_DSP_TYPE_LOWPASS},
        {AudioEffectType::HighPass, FMOD_DSP_TYPE_HIGHPASS},
        {AudioEffectType::Compressor, FMOD_DSP_TYPE_COMPRESSOR},
        {AudioEffectType::Delay, FMOD_DSP_TYPE_DELAY},
        {AudioEffectType::Reverb, FMOD_DSP_TYPE_SFXREVERB},
    }};
    struct ParameterEntry
    {
        AudioEffectType type;
        AudioEffectParameter parameter;
        int index;
    };
    constexpr std::array<ParameterEntry, 17> Parameters{{
        {AudioEffectType::LowPass, AudioEffectParameter::CutoffHz, FMOD_DSP_LOWPASS_CUTOFF},
        {AudioEffectType::LowPass, AudioEffectParameter::Resonance, FMOD_DSP_LOWPASS_RESONANCE},
        {AudioEffectType::HighPass, AudioEffectParameter::CutoffHz, FMOD_DSP_HIGHPASS_CUTOFF},
        {AudioEffectType::HighPass, AudioEffectParameter::Resonance, FMOD_DSP_HIGHPASS_RESONANCE},
        {AudioEffectType::Compressor, AudioEffectParameter::ThresholdDb, FMOD_DSP_COMPRESSOR_THRESHOLD},
        {AudioEffectType::Compressor, AudioEffectParameter::Ratio, FMOD_DSP_COMPRESSOR_RATIO},
        {AudioEffectType::Compressor, AudioEffectParameter::AttackMilliseconds, FMOD_DSP_COMPRESSOR_ATTACK},
        {AudioEffectType::Compressor, AudioEffectParameter::ReleaseMilliseconds, FMOD_DSP_COMPRESSOR_RELEASE},
        {AudioEffectType::Delay, AudioEffectParameter::DelayMilliseconds, FMOD_DSP_DELAY_CH0},
        {AudioEffectType::Reverb, AudioEffectParameter::DecayTimeMilliseconds, FMOD_DSP_SFXREVERB_DECAYTIME},
        {AudioEffectType::Reverb, AudioEffectParameter::EarlyDelayMilliseconds, FMOD_DSP_SFXREVERB_EARLYDELAY},
        {AudioEffectType::Reverb, AudioEffectParameter::LateDelayMilliseconds, FMOD_DSP_SFXREVERB_LATEDELAY},
        {AudioEffectType::Reverb, AudioEffectParameter::WetLevelDb, FMOD_DSP_SFXREVERB_WETLEVEL},
        {AudioEffectType::Reverb, AudioEffectParameter::DryLevelDb, FMOD_DSP_SFXREVERB_DRYLEVEL},
        {AudioEffectType::Reverb, AudioEffectParameter::DiffusionPercent, FMOD_DSP_SFXREVERB_DIFFUSION},
        {AudioEffectType::Reverb, AudioEffectParameter::DensityPercent, FMOD_DSP_SFXREVERB_DENSITY},
    }};

    [[nodiscard]] FMOD_DSP_TYPE ToFmodEffectType(
        const AudioEffectType type) noexcept
    {
        const auto found = std::ranges::find(Effects, type, &EffectEntry::type);
        return found != Effects.end() ? found->dsp : FMOD_DSP_TYPE_UNKNOWN;
    }

    [[nodiscard]] bool ApplyChannelControlResult(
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
}

bool FmodBusLifetime::IsValid() const noexcept
{
    return group.IsLive();
}

FmodAudioEffect::FmodAudioEffect(
    std::shared_ptr<FmodBusLifetime> busLifetime,
    FmodHandle<FMOD::DSP> dsp,
    const AudioEffectType type) noexcept
    : busLifetime_(std::move(busLifetime)),
      dsp_(std::move(dsp)),
      type_(type)
{
}

FmodAudioEffect::~FmodAudioEffect()
{
    // dsp_ then releases the DSP while its generation lives.
    if (dsp_.Get() != nullptr && HasLiveSystem())
        static_cast<void>(busLifetime_->group.Get()->removeDSP(dsp_.Get()));
}

AudioEffectType FmodAudioEffect::Type() const noexcept
{
    return type_;
}

bool FmodAudioEffect::SetBypass(
    const bool bypass,
    std::string& errorMessage)
{
    if (dsp_.Get() == nullptr || !HasLiveSystem())
    {
        errorMessage = "The FMOD effect is no longer valid.";
        return false;
    }
    return ApplyChannelControlResult(
        "FMOD::DSP::setBypass",
        dsp_.Get()->setBypass(bypass),
        errorMessage);
}

bool FmodAudioEffect::SetParameter(
    const AudioEffectParameter parameter,
    const float value,
    std::string& errorMessage)
{
    if (dsp_.Get() == nullptr || !HasLiveSystem())
    {
        errorMessage = "The FMOD effect is no longer valid.";
        return false;
    }

    const int index = ParameterIndex(parameter);
    if (index < 0)
    {
        errorMessage = "The requested parameter is not supported by this effect.";
        return false;
    }
    return ApplyChannelControlResult(
        "FMOD::DSP::setParameterFloat",
        dsp_.Get()->setParameterFloat(index, value),
        errorMessage);
}

bool FmodAudioEffect::HasLiveSystem() const noexcept
{
    // The bus lifetime's generation is set once, before any effect shares it.
    return busLifetime_ != nullptr && busLifetime_->IsValid();
}

int FmodAudioEffect::ParameterIndex(
    const AudioEffectParameter parameter) const noexcept
{
    const auto found = std::ranges::find_if(Parameters, [this, parameter](const ParameterEntry& entry)
        { return entry.type == type_ && entry.parameter == parameter; });
    return found != Parameters.end() ? found->index : -1;
}

FmodAudioBus::FmodAudioBus(
    FmodHandle<FMOD::ChannelGroup> group,
    std::string name)
    : busLifetime_(std::make_shared<FmodBusLifetime>(FmodBusLifetime{std::move(group)})),
      name_(std::move(name))
{
}

FmodAudioBus::~FmodAudioBus() = default;

std::string_view FmodAudioBus::Name() const noexcept
{
    return name_;
}

bool FmodAudioBus::SetVolume(
    const float volume,
    std::string& errorMessage)
{
    if (!HasLiveSystem())
    {
        errorMessage = "The FMOD bus is no longer valid.";
        return false;
    }
    return ApplyChannelControlResult(
        "FMOD::ChannelGroup::setVolume",
        busLifetime_->group.Get()->setVolume(volume),
        errorMessage);
}

bool FmodAudioBus::SetPitch(
    const float pitch,
    std::string& errorMessage)
{
    if (!HasLiveSystem())
    {
        errorMessage = "The FMOD bus is no longer valid.";
        return false;
    }
    return ApplyChannelControlResult(
        "FMOD::ChannelGroup::setPitch",
        busLifetime_->group.Get()->setPitch(pitch),
        errorMessage);
}

bool FmodAudioBus::SetMuted(
    const bool muted,
    std::string& errorMessage)
{
    if (!HasLiveSystem())
    {
        errorMessage = "The FMOD bus is no longer valid.";
        return false;
    }
    return ApplyChannelControlResult(
        "FMOD::ChannelGroup::setMute",
        busLifetime_->group.Get()->setMute(muted),
        errorMessage);
}

bool FmodAudioBus::AddFadePoint(
    const std::uint64_t dspClock,
    const float volume,
    const bool ramp,
    std::string& errorMessage)
{
    if (!HasLiveSystem())
    {
        errorMessage = "The FMOD bus is no longer valid.";
        return false;
    }
    const FMOD_RESULT result = ramp
        ? busLifetime_->group.Get()->setFadePointRamp(dspClock, volume)
        : busLifetime_->group.Get()->addFadePoint(dspClock, volume);
    return ApplyChannelControlResult(
        ramp
            ? "FMOD::ChannelGroup::setFadePointRamp"
            : "FMOD::ChannelGroup::addFadePoint",
        result,
        errorMessage);
}

bool FmodAudioBus::ClearFadePoints(
    const std::uint64_t beginDspClock,
    const std::uint64_t endDspClock,
    std::string& errorMessage)
{
    if (!HasLiveSystem())
    {
        errorMessage = "The FMOD bus is no longer valid.";
        return false;
    }
    return ApplyChannelControlResult(
        "FMOD::ChannelGroup::removeFadePoints",
        busLifetime_->group.Get()->removeFadePoints(beginDspClock, endDspClock),
        errorMessage);
}

std::unique_ptr<IAudioEffectBackend> FmodAudioBus::AddEffect(
    const AudioEffectType type,
    std::string& errorMessage)
{
    if (!HasLiveSystem())
    {
        errorMessage = "The FMOD bus is no longer valid.";
        return nullptr;
    }

    const FmodSystemGeneration& system = busLifetime_->group.System();
    FMOD::DSP* created = nullptr;
    FMOD_RESULT result = system.Native().createDSPByType(
        ToFmodEffectType(type),
        &created);
    if (result != FMOD_OK || created == nullptr)
    {
        errorMessage = FmodDetail::MakeFmodError("FMOD::System::createDSPByType", result);
        return nullptr;
    }
    // Released here if adding it or making its wrapper fails.
    FmodHandle<FMOD::DSP> dsp(created, system);

    result = busLifetime_->group.Get()->addDSP(0, dsp.Get());
    if (result != FMOD_OK)
    {
        errorMessage = FmodDetail::MakeFmodError("FMOD::ChannelGroup::addDSP", result);
        return nullptr;
    }

    errorMessage.clear();
    return std::make_unique<FmodAudioEffect>(
        busLifetime_,
        std::move(dsp),
        type);
}

FMOD::ChannelGroup* FmodAudioBus::NativeGroup() const noexcept
{
    return HasLiveSystem() ? busLifetime_->group.Get() : nullptr;
}

const std::shared_ptr<FmodBusLifetime>&
FmodAudioBus::SharedLifetime() const noexcept
{
    return busLifetime_;
}

bool FmodAudioBus::HasLiveSystem() const noexcept
{
    return busLifetime_ != nullptr && busLifetime_->IsValid();
}

} // namespace PhantomCore

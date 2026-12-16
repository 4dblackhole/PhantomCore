#pragma once

#include "FmodAudioBackend.h"

#include <fmod.hpp>

#include <cstdint>
#include <memory>
#include <string>


namespace PhantomCore
{
// Shared by the bus and each of its effects: an effect calls removeDSP on the group when it is
// released, so the group must not be released before the last effect.
struct FmodBusLifetime final
{
    // Released with the last owner while its generation lives.
    FmodHandle<FMOD::ChannelGroup> group;

    [[nodiscard]] bool IsValid() const noexcept;
};

class FmodAudioEffect final : public IAudioEffectBackend
{
public:
    FmodAudioEffect(
        std::shared_ptr<FmodBusLifetime> busLifetime,
        FmodHandle<FMOD::DSP> dsp,
        AudioEffectType type) noexcept;
    ~FmodAudioEffect() override;

    [[nodiscard]] AudioEffectType Type() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetBypass(
        bool bypass) override;
    [[nodiscard]] std::optional<std::string> SetParameter(
        AudioEffectParameter parameter,
        float value) override;

private:
    [[nodiscard]] bool HasLiveSystem() const noexcept;
    [[nodiscard]] int ParameterIndex(
        AudioEffectParameter parameter) const noexcept;

    // Shared with the bus and its other effects (FmodBusLifetime): the group outlives the last effect.
    std::shared_ptr<FmodBusLifetime> busLifetime_;
    // Declared after busLifetime_: it is released after the destructor removed it from the group.
    FmodHandle<FMOD::DSP> dsp_;
    AudioEffectType type_{};
};

class FmodAudioBus final : public IAudioBusBackend
{
public:
    FmodAudioBus(
        FmodHandle<FMOD::ChannelGroup> group,
        std::string name);
    ~FmodAudioBus() override;

    [[nodiscard]] std::string_view Name() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetVolume(
        float volume) override;
    [[nodiscard]] std::optional<std::string> SetPitch(
        float pitch) override;
    [[nodiscard]] std::optional<std::string> SetMuted(
        bool muted) override;
    [[nodiscard]] std::optional<std::string> AddFadePoint(
        std::uint64_t dspClock,
        float volume,
        bool ramp) override;
    [[nodiscard]] std::optional<std::string> ClearFadePoints(
        std::uint64_t beginDspClock,
        std::uint64_t endDspClock) override;
    [[nodiscard]] std::variant<std::unique_ptr<IAudioEffectBackend>, std::string> AddEffect(
        AudioEffectType type) override;

    [[nodiscard]] FMOD::ChannelGroup* NativeGroup() const noexcept;
    [[nodiscard]] const std::shared_ptr<FmodBusLifetime>&
        SharedLifetime() const noexcept;
    [[nodiscard]] bool HasLiveSystem() const noexcept;

private:
    // Shared with this bus's effects (FmodBusLifetime): the group outlives the last effect.
    std::shared_ptr<FmodBusLifetime> busLifetime_;
    std::string name_;
};

} // namespace PhantomCore

#pragma once

#include "FmodAudioBackend.h"

#include <fmod.hpp>

#include <cstdint>
#include <memory>
#include <optional>


// Owns one FMOD sound for as long as the Client-owned AudioClip exists.
namespace PhantomCore
{
class FmodAudioClip final : public IAudioClipBackend
{
public:
    explicit FmodAudioClip(FmodHandle<FMOD::Sound> sound) noexcept;
    // FMOD opens the sound by itself, so polling only reads its open state.
    AudioClipLoadState Poll(std::string& errorMessage) override;
    [[nodiscard]] AudioClipLoadState OpenState(std::string& errorMessage) const;
    std::optional<std::uint64_t> GetDurationMicroseconds(std::string& errorMessage) const override;

    [[nodiscard]] std::unique_ptr<IAudioVoiceBackend> Play(
        const AudioPlaybackSettings& settings,
        IAudioBusBackend* bus,
        std::string& errorMessage) override;

private:
    // The sound is never null; it is released with this clip while its generation lives.
    FmodHandle<FMOD::Sound> sound_;
};

} // namespace PhantomCore

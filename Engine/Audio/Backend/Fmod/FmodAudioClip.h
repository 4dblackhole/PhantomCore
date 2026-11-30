#pragma once

#include "FmodAudioBackend.h"

#include <fmod.hpp>

#include <cstdint>
#include <memory>


// Owns one FMOD sound for as long as the Client-owned AudioClip exists.
namespace PhantomCore
{
class FmodAudioClip final : public IAudioClipBackend
{
public:
    explicit FmodAudioClip(FmodHandle<FMOD::Sound> sound) noexcept;
    AudioClipLoadState LoadState(std::string& errorMessage) const override;
    bool GetDurationMicroseconds(std::uint64_t& duration, std::string& errorMessage) const override;

    [[nodiscard]] std::unique_ptr<IAudioVoiceBackend> Play(
        const AudioPlaybackSettings& settings,
        IAudioBusBackend* bus,
        std::string& errorMessage) override;

private:
    // The sound is never null; it is released with this clip while its generation lives.
    FmodHandle<FMOD::Sound> sound_;
};

} // namespace PhantomCore

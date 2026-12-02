#pragma once

#include "FmodAudioBackend.h"

#include <fmod.hpp>

#include <cstdint>
#include <memory>
#include <optional>


// Owns one FMOD sound for as long as the Client-owned AudioClip exists.
namespace PhantomCore
{
// A source that has to load a place before the native sound can be put there.
class IFmodSeekSource
{
public:
    virtual ~IFmodSeekSource() = default;
    // Starts loading that source position; true once reading can go on there. Called again until it is.
    [[nodiscard]] virtual bool PrepareSeek(std::uint64_t microseconds) = 0;
};

class FmodAudioClip final : public IAudioClipBackend
{
public:
    // seekSource: the owner of what the sound reads from, when it does not hold the whole source; it outlives the
    // clip and its voices.
    explicit FmodAudioClip(FmodHandle<FMOD::Sound> sound, IFmodSeekSource* seekSource = nullptr) noexcept;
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
    // Null when the sound reads from memory that holds all of it. Its owner owns this clip.
    IFmodSeekSource* seekSource_{};
};

} // namespace PhantomCore

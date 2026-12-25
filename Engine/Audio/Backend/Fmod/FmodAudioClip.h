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
    // Starts loading that source position. Loading until reading can go on there, and called again until it is;
    // the reason when the source stopped loading, which no later call changes.
    [[nodiscard]] virtual AudioPreparationStatus PrepareSeek(std::uint64_t microseconds) = 0;
    // Lends this object to Borrowed (see BorrowAnchor): a clip and its voices borrow their source.
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

private:
    // Last member of the interface, so it is checked first when the source goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

class FmodAudioClip final : public IAudioClipBackend
{
public:
    // seekSource: the owner of what the sound reads from, when it does not hold the whole source; it outlives the
    // clip and its voices.
    explicit FmodAudioClip(FmodHandle<FMOD::Sound> sound, IFmodSeekSource* seekSource = nullptr) noexcept;
    // FMOD opens the sound by itself, so polling only reads its open state.
    AudioClipStatus Poll() override;
    [[nodiscard]] AudioClipStatus OpenState() const;
    std::variant<std::uint64_t, std::string> GetDurationMicroseconds() const override;

    [[nodiscard]] std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> Play(
        const AudioPlaybackSettings& settings,
        IAudioBusBackend* bus) override;

private:
    // The sound is never null; it is released with this clip while its generation lives.
    FmodHandle<FMOD::Sound> sound_;
    // Empty when the sound reads from memory that holds all of it. Its owner owns this clip.
    Borrowed<IFmodSeekSource> seekSource_;
};

} // namespace PhantomCore

#pragma once

#include "System/AudioSystem.h"
#include "System/SampleChannelRing.h"

#include <array>
#include <cstddef>
#include <map>
#include <optional>


namespace PhantomCore
{
using AudioPlaybackId = std::uint64_t;

// Game-wide playback ownership. Call on the Client thread. IDs belong to
// this manager and are never reused, including after StopAll().
class AudioPlaybackManager final
{
public:
    AudioPlaybackManager() = default;
    ~AudioPlaybackManager();
    AudioPlaybackManager(const AudioPlaybackManager&) = delete;
    AudioPlaybackManager& operator=(const AudioPlaybackManager&) = delete;
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    // Retains the clip and optional bus until playback ends or is stopped.
    // A restart's earlier tail keeps its own bus (see Restart).
    // The caller must keep any parent buses and attached effects alive.
    // Empty, with the reason in errorMessage, when playback could not start.
    [[nodiscard]] std::optional<AudioPlaybackId> Play(
        std::shared_ptr<AudioClip> clip,
        const AudioPlaybackSettings& settings,
        std::shared_ptr<AudioBus> bus,
        std::string& errorMessage);
    // Borrowed pointer, invalidated by Stop, StopAll, a later Update, or a
    // Restart that replaces an ended channel. Reacquire it after Restart.
    [[nodiscard]] AudioVoice* FindVoice(AudioPlaybackId id) noexcept;
    [[nodiscard]] const AudioVoice* FindVoice(AudioPlaybackId id) const noexcept;
    // Restarts a live voice (a sample on a new channel beside its earlier tail,
    // a stream by seeking its one channel), or replaces an ended/stolen voice
    // under the same ID. Retains the clip and the new bus, and keeps the bus of
    // each earlier start the voice may still sound (SampleChannelRingSize
    // starts in all) until the voice ends. Active-channel errors propagate.
    [[nodiscard]] bool Restart(
        AudioPlaybackId id,
        const AudioPlaybackSettings& settings,
        std::shared_ptr<AudioBus> bus,
        std::string& errorMessage);
    [[nodiscard]] bool Stop(AudioPlaybackId id, std::string& errorMessage);
    // Best-effort stop of every voice; also used during Client shutdown.
    void StopAll() noexcept;
    void Update();
    [[nodiscard]] std::size_t PlaybackCount() const noexcept;

private:
    // The bus of each start a voice may still sound, in the round robin of the
    // voice's SampleChannelRing, so an earlier tail never outlives its bus.
    // A stream keeps an earlier bus no longer than the voice.
    class StartBuses final
    {
    public:
        explicit StartBuses(std::shared_ptr<AudioBus> first) noexcept;
        void Start(std::shared_ptr<AudioBus> bus) noexcept;

    private:
        // Shared with the Client, which made the bus and may route other voices to it.
        std::array<std::shared_ptr<AudioBus>, SampleChannelRingSize> slots_{};
        std::size_t next_{};
    };

    struct Playback
    {
        // Shared with the Client and its other voices: the voice borrows the clip's native sound, so the clip lives
        // while the playback does.
        std::shared_ptr<AudioClip> clip;
        StartBuses buses;
        std::unique_ptr<AudioVoice> voice;
    };
    std::map<AudioPlaybackId, Playback> playbacks_;
    // Empty once every ID has been handed out.
    std::optional<AudioPlaybackId> nextId_{1};
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

#pragma once
// Audio feature (mixer backend, internal): what the backend's clips, voices and buses share.

#include "Mixer/AudioMixer.h"
#include "System/AudioPlayback.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace PhantomCore
{
// The reason of every call on a clip, voice or bus that outlived its backend.
inline constexpr std::string_view MixerBackendGoneMessage = "The audio backend was shut down.";

// The mixer, and which source each playing mixer voice reads. Client thread only, but for the mixer's own Render.
class MixerCore final
{
public:
    explicit MixerCore(const AudioMixerLimits& limits);
    MixerCore(const MixerCore&) = delete;
    MixerCore& operator=(const MixerCore&) = delete;

    [[nodiscard]] AudioMixer& Mixer() noexcept { return mixer_; }
    [[nodiscard]] const AudioMixer& Mixer() const noexcept { return mixer_; }

    // Starts a mixer voice that reads the source (start.source is set here) and keeps the source until the mixer
    // thread has let go of it.
    [[nodiscard]] std::variant<MixerVoiceId, std::string> Start(
        std::shared_ptr<IMixerSource> source, MixerVoiceStart start);
    // Starts a live voice over from another place of the source it reads (start.source is set here), and gives the
    // id it has from now on.
    [[nodiscard]] std::variant<MixerVoiceId, std::string> Restart(MixerVoiceId voice, MixerVoiceStart start);
    // Stops every voice that reads the source: what releasing a clip does to its sounds.
    void StopSource(const IMixerSource& source);
    // Once per update: takes ended voices back from the mixer and lets go of their sources.
    void Collect();

private:
    struct Playing
    {
        MixerVoiceId voice;
        // Shared with the clip: the mixer thread reads a source until its voice's end is collected, which can be
        // after the Client destroyed the clip.
        std::shared_ptr<IMixerSource> source;
    };

    AudioMixer mixer_;
    // By voice slot.
    std::vector<Playing> playing_;
};

// A bus of the mixer backend. Destroying it leaves its voices and child buses playing under the master bus.
class MixerBus final : public IAudioBusBackend
{
public:
    MixerBus(std::weak_ptr<MixerCore> core, std::string name, MixerBusId id);
    ~MixerBus() override;
    MixerBus(const MixerBus&) = delete;
    MixerBus& operator=(const MixerBus&) = delete;

    [[nodiscard]] MixerBusId Id() const noexcept { return id_; }

    [[nodiscard]] std::string_view Name() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetVolume(float volume) override;
    [[nodiscard]] std::optional<std::string> SetPitch(float pitch) override;
    [[nodiscard]] std::optional<std::string> SetMuted(bool muted) override;
    [[nodiscard]] std::optional<std::string> AddFadePoint(std::uint64_t dspClock, float volume, bool ramp) override;
    [[nodiscard]] std::optional<std::string> ClearFadePoints(
        std::uint64_t beginDspClock, std::uint64_t endDspClock) override;
    [[nodiscard]] std::variant<std::unique_ptr<IAudioEffectBackend>, std::string> AddEffect(
        AudioEffectType type) override;

private:
    // Observed, not owned: the backend owns the core and can shut down before the Client lets go of the bus.
    std::weak_ptr<MixerCore> core_;
    std::string name_;
    MixerBusId id_;
};

// The mixer bus a Play or CreateBus call names: the master bus when null. A bus of another backend is a contract
// failure of the caller; every bus the Client holds came from this backend's CreateBus.
[[nodiscard]] MixerBusId MixerBusIdOf(const IAudioBusBackend* bus) noexcept;
} // namespace PhantomCore

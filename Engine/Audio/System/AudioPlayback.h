#pragma once

// Backend-neutral playback, mixer-bus, and DSP-effect contracts.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>


namespace PhantomCore
{
// Only Maker can make one, so only Maker constructs the audio object whose constructor takes it. The
// constructor is public because std::make_unique calls it.
template <class Maker>
class AudioCreationKey final
{
    friend Maker;
    AudioCreationKey() = default;
};

class AudioClip;
class AudioBus;
class AudioSystem;

enum class AudioLoadMode : std::uint8_t
{
    Sample,
    Stream,
    StreamAsync,
    // Async stream opening with an accurate duration/PCM seek table.
    StreamAsyncAccurate,
    // Decode a memory-resident sample without blocking the caller.
    SampleAsync,
    // As StreamAsyncAccurate, but only two blocks of a long source are decoded at a time (PcmBlockStream), so it is
    // ready sooner and takes less memory. Sources other than MP3 and Ogg Vorbis and time-stretched ones are decoded
    // whole.
    StreamAsyncBuffered,
};

enum class AudioEffectType : std::uint8_t
{
    LowPass,
    HighPass,
    Compressor,
    Delay,
    Reverb,
};

// A compact, backend-neutral parameter vocabulary. Parameters that do
// not apply to an effect are rejected by the backend with an error.
enum class AudioEffectParameter : std::uint8_t
{
    CutoffHz,
    Resonance,
    ThresholdDb,
    Ratio,
    AttackMilliseconds,
    ReleaseMilliseconds,
    DelayMilliseconds,
    DecayTimeMilliseconds,
    EarlyDelayMilliseconds,
    LateDelayMilliseconds,
    WetLevelDb,
    DryLevelDb,
    DiffusionPercent,
    DensityPercent,
};

struct AudioPlaybackSettings
{
    float volume{1.0F};
    float pitch{1.0F};
    bool startPaused{};
    // Empty starts at once and plays to the end. Set clocks use the same DSP
    // clock domain returned by AudioSystem::CaptureClockSnapshot().
    std::optional<std::uint64_t> startDspClock;
    std::optional<std::uint64_t> endDspClock;
    // Source-file position, independent of the output mixer's DSP clock.
    // Converted to the nearest source PCM frame by the backend.
    std::uint64_t startPositionMicroseconds{};
};

// dspClock is the mixer clock at performanceCounterTicks. When smoothed is
// true it is estimated from recent mixer blocks instead of read raw, so it
// does not carry the mixer's per-wake step error. It never decreases between
// snapshots of one mixer, but may lead the raw clock by up to about half a
// mixer wake period; schedule SetDelay starts at least one period ahead.
struct AudioClockSnapshot
{
    std::uint64_t dspClock{};
    int sampleRate{};
    std::int64_t performanceCounterTicks{};
    std::int64_t performanceCounterFrequency{};
    bool smoothed{};
};

enum class AudioPreparationState : std::uint8_t { Loading, Ready };
// Where the preparation of a voice is, or why it failed.
using AudioPreparationStatus = std::variant<AudioPreparationState, std::string>;

class IAudioBusBackend;
class AudioBus;

class IAudioVoiceBackend
{
public:
    virtual ~IAudioVoiceBackend() = default;
    // Synchronous backends are ready immediately. Async backends advance
    // pending source seeks here without blocking the caller.
    [[nodiscard]] virtual AudioPreparationStatus PreparationState()
    {
        return AudioPreparationState::Ready;
    }
    [[nodiscard]] virtual bool IsPlaying() const noexcept = 0;
    // Native channels sounding now: up to SampleChannelRingSize for a restarted sample, else one.
    [[nodiscard]] virtual std::size_t SoundingChannels() const noexcept { return IsPlaying() ? 1 : 0; }
    // Restarts at settings.startPositionMicroseconds. A sample starts on the next channel of its
    // SampleChannelRing, so a restart right after the sound ended in the mixer is never lost and the earlier
    // start's tail goes on (on its own bus, which the caller keeps alive as AudioPlaybackManager does; a paused
    // earlier tail is stopped); a stream seeks its one channel. The voice must still be controllable. A true return
    // accepts the restart; poll PreparationState before resuming clocks.
    [[nodiscard]] virtual bool Restart(
        const AudioPlaybackSettings& settings,
        IAudioBusBackend* bus,
        std::string& errorMessage) = 0;
    [[nodiscard]] virtual bool Stop(std::string& errorMessage) = 0;
    [[nodiscard]] virtual bool SetPaused(
        bool paused,
        std::string& errorMessage) = 0;
    [[nodiscard]] virtual bool SetVolume(
        float volume,
        std::string& errorMessage) = 0;
    [[nodiscard]] virtual bool SetPitch(
        float pitch,
        std::string& errorMessage) = 0;
    // An empty end plays to the end of the source.
    [[nodiscard]] virtual bool SetDelay(std::uint64_t startDspClock,
        std::optional<std::uint64_t> endDspClock, std::string& errorMessage) = 0;
};

class IAudioEffectBackend
{
public:
    virtual ~IAudioEffectBackend() = default;
    [[nodiscard]] virtual AudioEffectType Type() const noexcept = 0;
    [[nodiscard]] virtual bool SetBypass(
        bool bypass,
        std::string& errorMessage) = 0;
    [[nodiscard]] virtual bool SetParameter(
        AudioEffectParameter parameter,
        float value,
        std::string& errorMessage) = 0;
};

class IAudioBusBackend
{
public:
    virtual ~IAudioBusBackend() = default;
    [[nodiscard]] virtual std::string_view Name() const noexcept = 0;
    [[nodiscard]] virtual bool SetVolume(
        float volume,
        std::string& errorMessage) = 0;
    [[nodiscard]] virtual bool SetPitch(
        float pitch,
        std::string& errorMessage) = 0;
    [[nodiscard]] virtual bool SetMuted(
        bool muted,
        std::string& errorMessage) = 0;
    [[nodiscard]] virtual bool AddFadePoint(
        std::uint64_t dspClock,
        float volume,
        bool ramp,
        std::string& errorMessage) = 0;
    [[nodiscard]] virtual bool ClearFadePoints(
        std::uint64_t beginDspClock,
        std::uint64_t endDspClock,
        std::string& errorMessage) = 0;
    [[nodiscard]] virtual std::unique_ptr<IAudioEffectBackend> AddEffect(
        AudioEffectType type,
        std::string& errorMessage) = 0;
};

// Plays one AudioClip. It borrows the clip's native sound, so the clip must outlive the voice:
// destroy (or let AudioPlaybackManager drop) every voice of a clip before the clip itself.
// Destroying a voice stops what it still plays; keep it (AudioPlaybackManager keeps it to the end) to let it finish.
class AudioVoice final
{
public:
    AudioVoice(
        AudioCreationKey<AudioClip>,
        std::unique_ptr<IAudioVoiceBackend> implementation,
        std::shared_ptr<std::atomic_size_t> liveObjectCount);
    ~AudioVoice();

    AudioVoice(const AudioVoice&) = delete;
    AudioVoice& operator=(const AudioVoice&) = delete;
    AudioVoice(AudioVoice&&) = delete;
    AudioVoice& operator=(AudioVoice&&) = delete;

    [[nodiscard]] bool IsPlaying() const noexcept;
    // Native channels sounding now; a restarted sample sounds up to SampleChannelRingSize.
    [[nodiscard]] std::size_t SoundingChannels() const noexcept;
    // Poll before anchoring a transport clock or unpausing a prepared voice.
    [[nodiscard]] AudioPreparationStatus PreparationState();
    [[nodiscard]] bool Restart(
        const AudioPlaybackSettings& settings,
        AudioBus* bus,
        std::string& errorMessage);
    [[nodiscard]] bool Stop(std::string& errorMessage);
    [[nodiscard]] bool SetPaused(bool paused, std::string& errorMessage);
    [[nodiscard]] bool SetVolume(float volume, std::string& errorMessage);
    [[nodiscard]] bool SetPitch(float pitch, std::string& errorMessage);
    // An empty end plays to the end of the source.
    [[nodiscard]] bool SetDelay(std::uint64_t startDspClock,
        std::optional<std::uint64_t> endDspClock, std::string& errorMessage);

private:
    std::unique_ptr<IAudioVoiceBackend> implementation_;
    // Shared with the AudioSystem and its other live objects: a voice may outlive a Shutdown or a
    // new Initialize, and must still decrement the counter it incremented.
    std::shared_ptr<std::atomic_size_t> liveObjectCount_;
};

class AudioEffect final
{
public:
    AudioEffect(
        AudioCreationKey<AudioBus>,
        std::unique_ptr<IAudioEffectBackend> implementation,
        std::shared_ptr<std::atomic_size_t> liveObjectCount);
    ~AudioEffect();

    AudioEffect(const AudioEffect&) = delete;
    AudioEffect& operator=(const AudioEffect&) = delete;

    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] AudioEffectType Type() const noexcept;
    [[nodiscard]] bool SetBypass(bool bypass, std::string& errorMessage);
    [[nodiscard]] bool SetParameter(
        AudioEffectParameter parameter,
        float value,
        std::string& errorMessage);

private:
    std::unique_ptr<IAudioEffectBackend> implementation_;
    // Shared like AudioVoice's: the counter must outlive every object that counted itself.
    std::shared_ptr<std::atomic_size_t> liveObjectCount_;
};

class AudioBus final
{
public:
    AudioBus(
        AudioCreationKey<AudioSystem>,
        std::unique_ptr<IAudioBusBackend> implementation,
        std::shared_ptr<std::atomic_size_t> liveObjectCount);
    ~AudioBus();

    AudioBus(const AudioBus&) = delete;
    AudioBus& operator=(const AudioBus&) = delete;

    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] std::string_view Name() const noexcept;
    [[nodiscard]] bool SetVolume(float volume, std::string& errorMessage);
    [[nodiscard]] bool SetPitch(float pitch, std::string& errorMessage);
    [[nodiscard]] bool SetMuted(bool muted, std::string& errorMessage);
    [[nodiscard]] bool AddFadePoint(
        std::uint64_t dspClock,
        float volume,
        bool ramp,
        std::string& errorMessage);
    [[nodiscard]] bool ClearFadePoints(
        std::uint64_t beginDspClock,
        std::uint64_t endDspClock,
        std::string& errorMessage);
    [[nodiscard]] std::unique_ptr<AudioEffect> AddEffect(
        AudioEffectType type,
        std::string& errorMessage);

private:
    friend class AudioClip;
    friend class AudioVoice;
    friend class AudioSystem;

    std::unique_ptr<IAudioBusBackend> implementation_;
    // Shared like AudioVoice's; effects added here take a copy for themselves.
    std::shared_ptr<std::atomic_size_t> liveObjectCount_;
};

} // namespace PhantomCore

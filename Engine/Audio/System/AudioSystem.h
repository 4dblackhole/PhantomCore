#pragma once

// Audio feature: backend-neutral system, device, and clip contracts.

#include "System/Borrowed.h"
#include "System/AudioDevice.h"
#include "System/AudioPlayback.h"
#include "System/AudioMixerClock.h"
#include "Decode/PcmBlockStream.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>


namespace PhantomCore
{
// Hears what the mixer gives out: tests, measurements and the Offline output. Called on the mixer's thread (Offline:
// inside AudioSystem::Update), so it must return quickly.
class IAudioMixObserver
{
public:
    virtual ~IAudioMixObserver() = default;
    // Interleaved samples of one mixed block.
    virtual void OnMixed(std::span<const float> samples, std::uint32_t channels) noexcept = 0;
};

struct AudioConfig
{
    AudioOutputBackend preferredBackend{AudioOutputBackend::Automatic};
    // Empty uses the output API's default device.
    std::optional<int> driverIndex;
    int maxVirtualChannels{256};
    // Empty keeps the output driver's preferred mixer rate. Set a value only
    // when the game needs a fixed software-mixer rate.
    std::optional<int> sampleRate;
    // AudioOwnDspBufferLength asks for the output's own length. FMOD has none and refuses it.
    std::uint32_t dspBufferLength{256};
    int dspBufferCount{4};
    // Seconds of one block of a StreamAsyncBuffered clip. Shorter ones are for tests: they change places often.
    double streamBlockSeconds{PcmBlockStream::BlockSeconds};
    // What makes the reader of a StreamAsyncBuffered clip's file; empty is OpenSeekablePcm. For tests, which give a
    // reader that stops decoding where they want.
    SeekablePcmOpener streamReaderOpener;
    bool fallBackToWasapi{true};
    bool allowNoSoundFallback{true};
    // The window output plugins attach to (ASIO); borrowed for Initialize, the window outlives the audio system.
    void* nativeWindowHandle{};
    // Borrowed; outlives the audio system. Null when nothing listens.
    IAudioMixObserver* mixObserver{};
};

// A backend-specific clip owns one native sound object. The Client owns
// the public AudioClip wrapper, while FMOD and other implementation types
// remain outside the generated SDK header.
enum class AudioClipLoadState { Loading, Ready, Playing };
// Where loading is, or why it failed.
using AudioClipStatus = std::variant<AudioClipLoadState, std::string>;

class IAudioClipBackend
{
public:
    virtual ~IAudioClipBackend() = default;
    [[nodiscard]] virtual std::optional<std::string> PrepareTimeStretch(double playbackRate)
    {
        if (playbackRate == 1.0)
            return std::nullopt;
        return "This clip backend does not support time stretching.";
    }
    // Reads the state the last Poll reached; the reason instead while loading or after a failure.
    [[nodiscard]] virtual std::variant<std::uint64_t, std::string> GetDurationMicroseconds() const = 0;
    // Advances the loading work and reports where it is. Backends that open synchronously are Ready at once.
    [[nodiscard]] virtual AudioClipStatus Poll()
    {
        return AudioClipLoadState::Ready;
    }
    // See AudioClip::CancelLoading. Backends without cancellable loading work have nothing to stop.
    virtual bool CancelLoading() noexcept { return false; }
    [[nodiscard]] virtual std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> Play(
        const AudioPlaybackSettings& settings,
        IAudioBusBackend* bus) = 0;
};

class AudioClip final
{
public:
    AudioClip(
        AudioCreationKey<AudioSystem>,
        std::unique_ptr<IAudioClipBackend> implementation,
        std::shared_ptr<std::atomic_size_t> liveObjectCount);
    ~AudioClip();

    AudioClip(const AudioClip&) = delete;
    AudioClip& operator=(const AudioClip&) = delete;
    AudioClip(AudioClip&&) = delete;
    AudioClip& operator=(AudioClip&&) = delete;

    // Call immediately after asynchronous loading, before polling or playback.
    // Fixed rate 0.5..2.0, preserving pitch. Poll includes conversion.
    // Duration and all voice start positions remain in original source time.
    [[nodiscard]] std::optional<std::string> PrepareTimeStretch(double playbackRate);
    [[nodiscard]] bool IsValid() const noexcept;
    // The source duration once Poll has reached Ready or Playing; the reason instead before that or after a
    // failure. Reads only: it does not advance loading.
    [[nodiscard]] std::variant<std::uint64_t, std::string> GetDurationMicroseconds() const;
    // Advances asynchronous loading (decoding, time stretch, opening the native sound) and reports where it is,
    // or why it failed. Poll until Ready before playing an async stream. Releasing Loading or
    // Playing streams can wait for native I/O or the mixer to finish.
    [[nodiscard]] AudioClipStatus Poll();
    // Stops the decoding or time-stretch work of an async clip the caller no longer wants, before its native
    // sound is opened. A cancelled clip never becomes Ready: Poll reports Loading until the worker has
    // stopped (it checks between PCM blocks), then the reason, so polling or RetireClip releases it
    // without waiting for the whole file. Returns true when the load is cancelled (again on repeated calls),
    // false when the native sound already exists, the clip failed, or the backend has no such work.
    // Call on the Client thread, like Poll.
    bool CancelLoading() noexcept;
    [[nodiscard]] std::optional<std::string> Play();
    // Async source seeks may return a preparing, inaudible voice. Retain it
    // and poll PreparationState before scheduling/unpausing. The playback
    // manager also advances preparation during Update.
    // The voice borrows this clip's native sound: keep the clip alive until the voice is destroyed.
    // AudioPlaybackManager does this by holding the clip with each voice it plays.
    [[nodiscard]] std::variant<std::unique_ptr<AudioVoice>, std::string> Play(
        const AudioPlaybackSettings& settings,
        AudioBus* bus);

private:
    // Never null: only AudioSystem::LoadSound constructs a clip, from a backend clip it checked.
    std::unique_ptr<IAudioClipBackend> implementation_;
    // Shared like AudioVoice's: a clip may outlive a Shutdown or a new Initialize, and must still
    // decrement the counter it incremented.
    std::shared_ptr<std::atomic_size_t> liveObjectCount_;
};

// The backend controls exactly one native audio system and its current
// output. Driver enumeration is scoped to that current output and occurs
// only after initialization or a successful output-API change.
class IAudioBackend
{
public:
    virtual ~IAudioBackend() = default;

    [[nodiscard]] virtual std::optional<std::string> Initialize(
        const AudioConfig& config) = 0;
    virtual void Update() = 0;
    virtual void Shutdown() noexcept = 0;
    // Lines for the engine record (an output device that was removed or added) since the last call.
    [[nodiscard]] virtual std::vector<std::string> TakeRecords()
    {
        return {};
    }
    // Waits until what released clips left to the backend's own threads (the sources that read their files) is
    // destroyed. A backend that destroys everything at once has nothing to wait for.
    virtual void FinishReleases()
    {
    }

    [[nodiscard]] virtual std::string_view Name() const noexcept = 0;
    [[nodiscard]] virtual AudioOutputBackend RequestedOutput() const noexcept = 0;
    [[nodiscard]] virtual AudioOutputBackend ActiveOutput() const noexcept = 0;
    [[nodiscard]] virtual std::optional<std::string> SetOutputBackend(
        AudioOutputBackend backend) = 0;

    [[nodiscard]] virtual int DriverCount() const noexcept = 0;
    [[nodiscard]] virtual const std::vector<AudioDeviceInfo>&
        OutputDrivers() const noexcept = 0;
    // Empty when the output has no device in use.
    [[nodiscard]] virtual std::optional<int> ActiveDriverIndex() const noexcept = 0;
    [[nodiscard]] virtual std::optional<std::string> SetOutputDriver(
        int driverIndex) = 0;
    // AudioSystem::SetExclusiveOutputHeld. A backend that holds no device alone has nothing to let go of.
    [[nodiscard]] virtual bool ExclusiveOutputHeld() const noexcept
    {
        return true;
    }
    [[nodiscard]] virtual std::optional<std::string> SetExclusiveOutputHeld(const bool held)
    {
        static_cast<void>(held);
        return std::nullopt;
    }
    // The output's default device instead of a chosen one.
    [[nodiscard]] virtual std::optional<std::string> UseDefaultOutputDriver()
    {
        return "This audio backend cannot go back to the default output device.";
    }

    // Empty when the driver's own rate was asked for.
    [[nodiscard]] virtual std::optional<int> RequestedSampleRate() const noexcept = 0;
    [[nodiscard]] virtual int SampleRate() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t DspBufferLength() const noexcept = 0;
    [[nodiscard]] virtual int DspBufferCount() const noexcept = 0;
    [[nodiscard]] virtual double EstimatedDspLatencyMilliseconds() const noexcept = 0;
    [[nodiscard]] virtual std::optional<std::string> SetSampleRate(
        int sampleRate) = 0;
    [[nodiscard]] virtual std::optional<std::string> SetDspBufferSize(
        std::uint32_t bufferLength,
        int bufferCount) = 0;
    // A backend that takes any length and has none of its own says nothing else.
    [[nodiscard]] virtual AudioBufferLengths DspBufferLengths() const noexcept
    {
        return {};
    }
    // Whether SetDspBufferSize opens the output again under the clips, voices and buses that live. False: it starts
    // the mixer anew, which they do not outlive.
    [[nodiscard]] virtual bool KeepsSoundsThroughBufferChange() const noexcept
    {
        return false;
    }

    [[nodiscard]] virtual std::uint64_t DspClock() const noexcept = 0;
    // The clock at a QPC time, without block steps when the backend can
    // observe its mixer. Backends that cannot return the raw clock.
    [[nodiscard]] virtual AudioMixerClockEstimate EstimateDspClock(
        const std::int64_t performanceCounterTicks) noexcept
    {
        static_cast<void>(performanceCounterTicks);
        return AudioMixerClockEstimate{DspClock(), false};
    }
    // AudioClockSnapshot::outputLatencyFrames. A backend that cannot observe its device reports 0.
    [[nodiscard]] virtual std::uint32_t OutputLatencyFrames() const noexcept
    {
        return 0;
    }
    // AudioSystem::SetClockCorrection. A backend that leaves its device's clock alone can only have it off.
    [[nodiscard]] virtual bool SupportsClockCorrection() const noexcept
    {
        return false;
    }
    [[nodiscard]] virtual bool ClockCorrection() const noexcept
    {
        return false;
    }
    [[nodiscard]] virtual std::optional<std::string> SetClockCorrection(const bool corrects)
    {
        if (!corrects)
            return std::nullopt;
        return std::string(Name()) + " does not correct a device's clock.";
    }
    [[nodiscard]] virtual std::variant<std::unique_ptr<IAudioBusBackend>, std::string> CreateBus(
        std::string_view name,
        IAudioBusBackend* parent) = 0;
};

using AudioBackendFactory = std::unique_ptr<IAudioBackend> (*)();
using AudioClipBackendFactory = std::variant<std::unique_ptr<IAudioClipBackend>, std::string> (*)(
    IAudioBackend& backend,
    const std::filesystem::path& path,
    AudioLoadMode loadMode);

[[nodiscard]] std::unique_ptr<IAudioBackend> CreateFmodAudioBackend();
[[nodiscard]] std::variant<std::unique_ptr<IAudioClipBackend>, std::string>
    CreateFmodAudioClipBackend(
        IAudioBackend& backend,
        const std::filesystem::path& path,
        AudioLoadMode loadMode);

// PhantomAudio (the audio library of its own repository: a mixer, WASAPI shared, NoSound and Offline outputs) in place
// of FMOD, given to AudioSystem::Initialize as a pair. Automatic plays through WASAPI shared on the system's default
// device, follows that device when the system's default changes, and opens again when a device is lost (NoSound stands
// in while nothing opens). Buses take no effects yet. Every clip is decoded whole into memory.
[[nodiscard]] std::unique_ptr<IAudioBackend> CreatePhantomAudioBackend();
[[nodiscard]] std::variant<std::unique_ptr<IAudioClipBackend>, std::string>
    CreatePhantomAudioClipBackend(
        IAudioBackend& backend,
        const std::filesystem::path& path,
        AudioLoadMode loadMode);

// Public backend-neutral service exposed to the rest of the engine. It
// owns the backend and temporarily retains clips explicitly retired by
// the Client. Other AudioClip objects are owned by their callers.
class AudioSystem final
{
public:
    AudioSystem() = default;
    ~AudioSystem();

    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    [[nodiscard]] std::optional<std::string> Initialize(
        const AudioConfig& config,
        AudioBackendFactory backendFactory,
        AudioClipBackendFactory clipFactory);
    void Update();
    // Lines for the engine record from the backend since the last call (the engine writes them to its sink).
    [[nodiscard]] std::vector<std::string> TakeRecords();
    // Retain a stopped/cancelled async clip until native I/O has settled.
    // Call only on the Client thread; Update polls it and releases it once Ready or Failed.
    void RetireClip(std::shared_ptr<AudioClip> clip);
    // Lets go of a clip nobody will hear (a song left behind by a song change, a play or an editor source that
    // ends). When this was its last owner, its decoding or time-stretch stops now (AudioClip::CancelLoading)
    // instead of running to the end of the file; a clip that a voice or another owner still holds keeps loading.
    // Then it is retired like RetireClip. Never throws; a clip that cannot be retired is released here.
    void DiscardClip(std::shared_ptr<AudioClip> clip) noexcept;
    // Releases every retired clip now instead of at a later Update, waiting for native work that still runs (a
    // sound that is opening, a decode that is stopping) and for the backend to destroy what reads their files. When
    // it returns, their files are closed: for a caller that deletes or replaces them next. Call only on the Client
    // thread. A clip a voice or another owner still holds stays open with them.
    void ReleaseRetiredClips();
    void Shutdown() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] std::string_view BackendName() const noexcept;
    [[nodiscard]] AudioOutputBackend RequestedOutput() const noexcept;
    [[nodiscard]] AudioOutputBackend ActiveOutput() const noexcept;
    [[nodiscard]] std::optional<std::string> SetOutputBackend(
        AudioOutputBackend backend);
    // Whether a device asked for with WasapiExclusive is held now; true after Initialize. False lets go of it while
    // the request stays: Wasapi plays on it meanwhile, so other programs are heard again (a game that is not in
    // front). True takes it again; when it cannot be taken Wasapi plays on and ActiveOutput tells. Each change opens
    // the device anew, a short gap in the sound, and clips and voices play on. With another output asked for, and on
    // a backend that holds no device alone, it changes nothing.
    [[nodiscard]] bool ExclusiveOutputHeld() const noexcept;
    [[nodiscard]] std::optional<std::string> SetExclusiveOutputHeld(bool held);

    [[nodiscard]] int DriverCount() const noexcept;
    [[nodiscard]] const std::vector<AudioDeviceInfo>&
        OutputDrivers() const noexcept;
    // Empty when no device is in use (no backend, or the output has none).
    [[nodiscard]] std::optional<int> ActiveDriverIndex() const noexcept;
    [[nodiscard]] std::optional<std::string> SetOutputDriver(
        int driverIndex);
    // Lets go of a chosen device for the output's default one. PhantomAudio follows the system's default from then
    // on; FMOD plays on the device that is the default now.
    [[nodiscard]] std::optional<std::string> UseDefaultOutputDriver();

    // Empty when the driver's own rate was asked for, and before Initialize.
    [[nodiscard]] std::optional<int> RequestedSampleRate() const noexcept;
    [[nodiscard]] int SampleRate() const noexcept;
    [[nodiscard]] std::uint32_t DspBufferLength() const noexcept;
    [[nodiscard]] int DspBufferCount() const noexcept;
    [[nodiscard]] double EstimatedDspLatencyMilliseconds() const noexcept;
    [[nodiscard]] std::optional<std::string> SetSampleRate(
        int sampleRate);
    // Refused while Client-owned clips, voices, buses or effects live, unless ChangesDspBufferWhilePlaying.
    [[nodiscard]] std::optional<std::string> SetDspBufferSize(
        std::uint32_t bufferLength,
        int bufferCount);
    // The lengths the output in use opens as asked for, and its own; before Initialize, any length and no own one.
    [[nodiscard]] AudioBufferLengths DspBufferLengths() const noexcept;
    // Whether SetDspBufferSize keeps what plays: the output is opened again under it and the clock goes on
    // (PhantomAudio). False for a backend whose mixer starts anew (FMOD).
    [[nodiscard]] bool ChangesDspBufferWhilePlaying() const noexcept;

    // What becomes of the sound on a device whose clock runs further off the system's than the backend can match by a
    // change of speed nobody hears (a thousandth; usual devices are off by a hundredth of that and sound the same either
    // way). Off, as after Initialize: the sound is left whole and parts from the system clock by the rest. On: whenever
    // it is half a millisecond off its time it is moved back there. Holds at once and for every output from then on;
    // clips and voices may play. The reason when the backend cannot (SupportsClockCorrection).
    [[nodiscard]] bool SupportsClockCorrection() const noexcept;
    [[nodiscard]] bool ClockCorrection() const noexcept;
    [[nodiscard]] std::optional<std::string> SetClockCorrection(bool corrects);

    [[nodiscard]] std::uint64_t DspClock() const noexcept;
    // Both clocks now. On the Offline output the QPC ticks are the mixed sound's length, not the real time.
    [[nodiscard]] AudioClockSnapshot CaptureClockSnapshot() noexcept;
    [[nodiscard]] std::variant<std::unique_ptr<AudioClip>, std::string> LoadSound(
        const std::filesystem::path& path,
        AudioLoadMode loadMode);
    [[nodiscard]] std::variant<std::unique_ptr<AudioClip>, std::string> LoadSound(
        const std::filesystem::path& path);
    [[nodiscard]] std::variant<std::unique_ptr<AudioBus>, std::string> CreateBus(
        std::string_view name,
        AudioBus* parent);

private:
    [[nodiscard]] std::optional<std::string> InitializeExactBackend(
        const AudioConfig& config,
        AudioBackendFactory factory);
    [[nodiscard]] std::optional<std::string> CanRestartMixer() const;

    // Null until Initialize succeeds and after Shutdown; a backend that failed to initialize is never kept.
    std::unique_ptr<IAudioBackend> backend_;
    AudioClipBackendFactory clipFactory_{};
    // Counts this initialization's live clips, voices, effects and buses. Each of them holds a copy, since
    // they can outlive the Shutdown that drops this one; Initialize starts a fresh counter.
    std::shared_ptr<std::atomic_size_t> liveObjectCount_;
    // Clips the Client let go while they still load natively (RetireClip, DiscardClip): shared because a voice or
    // the Client may hold the same clip; kept until polling finds no native work left (Update).
    std::vector<std::shared_ptr<AudioClip>> retiredClips_;
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

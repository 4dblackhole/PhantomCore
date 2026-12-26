#pragma once
// Audio feature (internal): the backend that plays through PhantomAudio, the audio library of its own repository
// (Dependencies/PhantomAudio: the mixer, the outputs and the following of devices). The library's types do not leave
// this folder.

#include "Decode/BackgroundRelease.h"
#include "Decode/PcmBlockStream.h"
#include "System/AudioMixerClock.h"
#include "System/AudioSystem.h"

#include <PhantomAudio.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace PhantomCore
{
// The reason of every call on a clip, voice or bus that outlived its backend.
inline constexpr std::string_view PhantomAudioGoneMessage = "The audio backend was shut down.";

// A library call's answer as the engine gives it. The library's text lives only until the next call, so it is copied.
[[nodiscard]] std::optional<std::string> ReasonOf(const PhantomAudio::Result& result);

// The library and what its clips need beside it.
struct PhantomAudioCore final
{
    double streamBlockSeconds{PcmBlockStream::BlockSeconds};
    // AudioConfig::streamReaderOpener; empty is OpenSeekablePcm.
    SeekablePcmOpener streamReaderOpener;
    // What released clips have to say.
    std::vector<std::string> records;
    // Decoded PCM and files read in blocks are let go here. Declared before the library, which hands PCM back when it
    // goes.
    BackgroundRelease release;
    PhantomAudio::System library;
};

// What the library does (docs of its own: Dependencies/PhantomAudio/Docs): Automatic plays through WASAPI shared on
// the system's default device and follows it; a lost device is opened again and NoSound stands in while nothing
// opens; the clock, voices and buses go on across every change of stream, and a clock value is mixed at the same
// moment of the system clock whichever stream plays it.
//
// What stays here: the engine's contracts over it (clips, voices, buses), and the clock estimator. The library tells
// every mixed block (BlockObserver) and counts in ClockEpoch how often the clock's relation to the system clock began
// anew; the estimator forgets its history then.
//
// A device's stream asks at every wake for the frames it played, NoSound and Offline for whole blocks; the estimator is
// told which (AudioMixerWakes). Music is scheduled by the estimate and a sound that is played at once goes into the next
// block: only a right estimate keeps the two together whatever the buffer.
//
// Initialize, Update, Shutdown and every setter run on one thread, the Client's; the library enters a COM apartment
// there for the device outputs.
class PhantomAudioBackend final : public IAudioBackend
{
public:
    PhantomAudioBackend();
    ~PhantomAudioBackend() override;
    PhantomAudioBackend(const PhantomAudioBackend&) = delete;
    PhantomAudioBackend& operator=(const PhantomAudioBackend&) = delete;

    // Expired before Initialize and after Shutdown.
    [[nodiscard]] std::weak_ptr<PhantomAudioCore> Core() const noexcept { return core_; }

    [[nodiscard]] std::optional<std::string> Initialize(const AudioConfig& config) override;
    void Update() override;
    void Shutdown() noexcept override;
    [[nodiscard]] std::vector<std::string> TakeRecords() override;
    void FinishReleases() override;
    [[nodiscard]] std::string_view Name() const noexcept override;
    [[nodiscard]] AudioOutputBackend RequestedOutput() const noexcept override;
    [[nodiscard]] AudioOutputBackend ActiveOutput() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetOutputBackend(AudioOutputBackend backend) override;
    [[nodiscard]] int DriverCount() const noexcept override;
    [[nodiscard]] const std::vector<AudioDeviceInfo>& OutputDrivers() const noexcept override;
    [[nodiscard]] std::optional<int> ActiveDriverIndex() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetOutputDriver(int driverIndex) override;
    [[nodiscard]] bool ExclusiveOutputHeld() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetExclusiveOutputHeld(bool held) override;
    [[nodiscard]] std::optional<std::string> UseDefaultOutputDriver() override;
    [[nodiscard]] std::optional<int> RequestedSampleRate() const noexcept override;
    [[nodiscard]] int SampleRate() const noexcept override;
    [[nodiscard]] std::uint32_t DspBufferLength() const noexcept override;
    [[nodiscard]] int DspBufferCount() const noexcept override;
    [[nodiscard]] double EstimatedDspLatencyMilliseconds() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetSampleRate(int sampleRate) override;
    [[nodiscard]] std::optional<std::string> SetDspBufferSize(std::uint32_t bufferLength, int bufferCount) override;
    [[nodiscard]] AudioBufferLengths DspBufferLengths() const noexcept override;
    [[nodiscard]] bool KeepsSoundsThroughBufferChange() const noexcept override { return true; }
    [[nodiscard]] std::uint64_t DspClock() const noexcept override;
    [[nodiscard]] AudioMixerClockEstimate EstimateDspClock(std::int64_t performanceCounterTicks) noexcept override;
    [[nodiscard]] std::uint32_t OutputLatencyFrames() const noexcept override;
    [[nodiscard]] bool SupportsClockCorrection() const noexcept override { return true; }
    [[nodiscard]] bool ClockCorrection() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetClockCorrection(bool corrects) override;
    [[nodiscard]] std::variant<std::unique_ptr<IAudioBusBackend>, std::string> CreateBus(
        std::string_view name, IAudioBusBackend* parent) override;

private:
    // The output's thread, after every block: records it for the clock estimate and the mix observer.
    static void OnBlock(void* context, const PhantomAudio::BlockInfo& block) noexcept;
    // After every call that can change the stream: starts the estimator's history anew when the library's clock
    // began anew, reads the devices and takes the library's records.
    void Follow();
    // Starts the estimator's history anew for the stream that plays.
    void ResetClockEstimate() noexcept;
    void ReadDevices();

    // Shared with nobody: clips, voices and buses observe it (weak_ptr) to know whether the backend still stands.
    std::shared_ptr<PhantomAudioCore> core_;
    AudioMixerClockEstimator clock_;
    // The library's ClockEpoch the estimator's history belongs to.
    std::uint64_t clockEpoch_{};
    // The count the Client asked for; the library has blocks of one length and a buffer it sizes itself.
    int bufferCount_{};
    IAudioMixObserver* observer_{}; // style-allow(raw-pointer-member): borrowed from AudioConfig, which outlives the audio system
    // The devices of the output whose devices the Client sees, as last read; empty without a device output.
    std::vector<AudioDeviceInfo> devices_;
    std::vector<std::string> records_;
};

// The library's bus a Play or CreateBus call names: the master bus when null. A bus of another backend is a contract
// failure of the caller; every bus the Client holds came from this backend's CreateBus.
[[nodiscard]] PhantomAudio::BusId PhantomAudioBusIdOf(const IAudioBusBackend* bus) noexcept;

// The core's library, to observe: it expires with the core. Empty without a core.
[[nodiscard]] std::weak_ptr<PhantomAudio::System> LibraryOf(const std::shared_ptr<PhantomAudioCore>& core) noexcept;
} // namespace PhantomCore

#pragma once
// Audio feature (internal): the backend made of the engine's own mixer and outputs.

#include "Backend/Mixer/MixerCore.h"
#include "Output/AudioOutput.h"
#include "Output/AudioStreamHandover.h"
#include "System/AudioMixerClock.h"
#include "System/AudioSystem.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace PhantomCore
{
// Offline and NoSound outputs only: a request for a device output is refused with a reason, so AudioSystem's fallback
// ends at NoSound.
//
// One timeline across the streams: when the output changes (another kind, another block length, later another device
// or a lost one opened again), the mixer's clock, voices and buses go on.
// - While a voice is live the new stream is asked for the mixer's rate, whatever the device's own is; the output
//   converts. With no voice live it is asked for what the Client asked (empty: the device's own), and a new rate
//   starts the mixer over (the clock returns to 0). SetSampleRate always starts it over; AudioSystem refuses that
//   call while the Client holds a clip, voice or bus.
// - The time that passed between the last block of one stream and the first of the next is skipped on the timeline
//   (AudioStreamHandover), as if the stream had gone on unheard: the clock stays on its line of the system clock,
//   sounding voices are where the clock says, and paused voices keep their place.
class MixerAudioBackend final : public IAudioBackend, private IAudioOutputSource
{
public:
    MixerAudioBackend();
    ~MixerAudioBackend() override;
    MixerAudioBackend(const MixerAudioBackend&) = delete;
    MixerAudioBackend& operator=(const MixerAudioBackend&) = delete;

    // Expired before Initialize and after Shutdown.
    [[nodiscard]] std::weak_ptr<MixerCore> Core() const noexcept { return core_; }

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
    [[nodiscard]] std::optional<int> RequestedSampleRate() const noexcept override;
    [[nodiscard]] int SampleRate() const noexcept override;
    [[nodiscard]] std::uint32_t DspBufferLength() const noexcept override;
    [[nodiscard]] int DspBufferCount() const noexcept override;
    [[nodiscard]] double EstimatedDspLatencyMilliseconds() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetSampleRate(int sampleRate) override;
    [[nodiscard]] std::optional<std::string> SetDspBufferSize(std::uint32_t bufferLength, int bufferCount) override;
    [[nodiscard]] std::uint64_t DspClock() const noexcept override;
    [[nodiscard]] AudioMixerClockEstimate EstimateDspClock(std::int64_t performanceCounterTicks) noexcept override;
    [[nodiscard]] std::uint32_t OutputLatencyFrames() const noexcept override;
    [[nodiscard]] std::variant<std::unique_ptr<IAudioBusBackend>, std::string> CreateBus(
        std::string_view name, IAudioBusBackend* parent) override;

private:
    // The output's thread: mixes the block, then records it for the clock estimate and the mix observer.
    void Render(const AudioOutputBlock& block) noexcept override;

    // Opens an output of the kind and makes it the one in use. When that fails, the output in use stays as it was.
    [[nodiscard]] std::optional<std::string> Open(
        AudioOutputBackend kind, std::optional<int> sampleRate, std::uint32_t blockFrames);
    // The rate a stream that takes over the timeline is asked for: the mixer's while a voice is live.
    [[nodiscard]] std::optional<int> RateToKeep() const noexcept;
    // Sets the mixer to the stream's rate and starts the output on it. Nothing renders while this runs.
    [[nodiscard]] std::optional<std::string> StartOn(IAudioOutput& output, const AudioOutputStream& stream);
    void CloseOutput() noexcept;

    // Shared with nobody: clips, voices and buses observe it (weak_ptr) to know whether the backend still stands.
    std::shared_ptr<MixerCore> core_;
    AudioMixerClockEstimator clock_;
    AudioStreamHandover handover_;
    // Frames the last change of stream skipped, until Update writes them to the engine record; written by the
    // output's thread.
    std::atomic<std::uint64_t> handoverFrames_{};
    // The latency of the block mixed last; written by the output's thread.
    std::atomic<std::uint32_t> latencyFrames_{};
    std::unique_ptr<IAudioOutput> output_;
    AudioOutputStream stream_{};
    AudioOutputBackend requested_{AudioOutputBackend::Automatic};
    AudioOutputBackend active_{AudioOutputBackend::NoSound};
    std::optional<int> requestedRate_;
    std::uint32_t bufferLength_{};
    int bufferCount_{};
    IAudioMixObserver* observer_{}; // style-allow(raw-pointer-member): borrowed from AudioConfig, which outlives the audio system
    // Deviceless outputs have no devices; the list stays empty until an output with devices exists.
    std::vector<AudioDeviceInfo> devices_;
    std::vector<std::string> records_;
};
} // namespace PhantomCore

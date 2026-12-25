#pragma once
// Audio feature (internal): the backend made of the engine's own mixer and outputs.

#include "Backend/Mixer/MixerCore.h"
#include "Output/AudioOutput.h"
#include "Output/AudioStreamHandover.h"
#include "System/AudioMixerClock.h"
#include "System/AudioSystem.h"
#include "System/ComApartment.h"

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
// Plays through the outputs its factory makes: WASAPI shared, NoSound and Offline with the engine's own (Automatic is
// the best device output there is, WASAPI shared for now; a kind the factory does not make is refused with a reason,
// so AudioSystem's fallback goes on to the next).
//
// Devices. The output plays on the device the Client chose (AudioConfig::driverIndex, SetOutputDriver) for as long as
// it is there, and otherwise on the system's default device, which it follows when the system's default changes. A
// chosen device that is gone is forgotten. Devices are told apart by name, as the Client sees them.
// - A lost device (removed, or taken away): the output opens again on what is left.
// - Nothing opens: a NoSound output stands in, so the timeline goes on unheard, while the device output waits. It is
//   tried again whenever its device list changes, a few times shortly after (a device that was just plugged is not
//   ready at once), and whenever the Client sets the output, the device, the rate or the buffer.
//
// The order of a change.
// - Another device or block length on the output in use: stop, open (the output lets go of its device first), start.
//   When that does not open, the stream that played is opened again, and NoSound stands in when that fails too. An
//   output that holds its device alone (WASAPI exclusive, ASIO) can be opened again in no other order.
// - Another kind of output: it is opened before the one in use stops, so a failure leaves the sound as it was.
//
// One timeline across the streams: when the output changes (another kind, block length or device, or a lost one
// opened again), the mixer's clock, voices and buses go on.
// - While a voice is live the new stream is asked for the mixer's rate, whatever the device's own is; the output
//   converts (WASAPI shared: with Windows' converter and the normal buffer, the small buffer takes no conversion).
//   With no voice live it is asked for what the Client asked (empty: the device's own), and a new rate starts the
//   mixer over (the clock returns to 0). SetSampleRate always starts it over; AudioSystem refuses that call while
//   the Client holds a clip, voice or bus. The backend never starts the mixer over by itself to get the small
//   buffer back: only the Client knows when nothing of its own counts on the clock.
// - The frame at a clock value is heard at the same moment of the system clock whatever stream plays it
//   (AudioStreamHandover). Time that passed between two streams is skipped on the timeline, as if the stream had gone
//   on unheard; a stream that would play the next frame before its time (the one before was closed with sound mixed
//   ahead that nobody heard) starts with silence while the clock stands still. Paused voices keep their place.
//
// Initialize, Update, Shutdown and every setter run on one thread, the Client's; the backend is made and destroyed
// on it too, because it enters a COM apartment there for the device outputs.
class MixerAudioBackend final : public IAudioBackend, private IAudioOutputSource
{
public:
    explicit MixerAudioBackend(AudioOutputFactory outputs);
    ~MixerAudioBackend() override;
    MixerAudioBackend(const MixerAudioBackend&) = delete;
    MixerAudioBackend& operator=(const MixerAudioBackend&) = delete;

    // Expired before Initialize and after Shutdown.
    [[nodiscard]] std::weak_ptr<MixerCore> Core() const noexcept { return core_; }

    [[nodiscard]] std::optional<std::string> Initialize(const AudioConfig& config) override;
    void Update() override;
    void Shutdown() noexcept override;
    [[nodiscard]] std::vector<std::string> TakeRecords() override;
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

    // Makes an output of the kind the one in use, on the chosen device or the default one: the waiting output or a
    // new one when the kind is another than the one in use, else Reopen.
    [[nodiscard]] std::optional<std::string> Use(
        AudioOutputBackend requested, std::optional<int> sampleRate, std::uint32_t blockFrames);
    // Opens `next` while the output in use still plays, then stops that one and starts `next`. When it fails the
    // output in use plays on.
    [[nodiscard]] std::optional<std::string> TakeOver(
        IAudioOutput& next, std::optional<int> sampleRate, std::uint32_t blockFrames);
    // Opens the output in use again with another device, rate or block length. When it fails, the stream that played
    // is opened again, and NoSound stands in when that fails too.
    [[nodiscard]] std::optional<std::string> Reopen(std::optional<int> sampleRate, std::uint32_t blockFrames);
    // The rate or the block length changed: back onto the waiting device output when there is one and it opens,
    // else Reopen.
    [[nodiscard]] std::optional<std::string> Apply(std::optional<int> sampleRate, std::uint32_t blockFrames);
    // Opens a stopped output and starts it. When it fails the output is closed.
    [[nodiscard]] std::optional<std::string> OpenAndStart(
        IAudioOutput& output, const std::optional<std::string>& device, std::optional<int> sampleRate, std::uint32_t blockFrames);
    // The output in use is closed and nothing of its kind opens: it waits (when it has devices), and NoSound plays.
    void StandIn(const std::string& reason);
    // The stream ended by itself: opens the output again on what is left.
    void Recover(const std::string& reason);
    // The devices of the output in use changed: goes to the system's default when that is to be followed and is
    // another now, or when the chosen device is gone.
    void FollowDevices();
    // Tries the waiting output again.
    void ReturnToDevice();
    // Whether one of the few tries shortly after NoSound stood in is due.
    [[nodiscard]] bool RetryDue() noexcept;
    // The device the Client chose is no longer in the list: forgets the choice.
    void ForgetChoiceIfGone();
    // Reads the device list again and finds the device in use in it.
    void RefreshDevices();
    // Notes in the engine record what plays now.
    void RecordStream();
    // Notes in the engine record how often the output ran out since the last note.
    [[nodiscard]] std::uint64_t RecordShifts();
    void RecordStandstills();
    // The output whose devices the Client sees: the one in use, or the waiting one. Null without a device output.
    [[nodiscard]] IAudioOutput* DeviceOutput() const noexcept;
    // The rate a stream that takes over the timeline is asked for: the mixer's while a voice is live.
    [[nodiscard]] std::optional<int> RateToKeep() const noexcept;
    // Sets the mixer to the stream's rate and starts the output on it. Nothing renders while this runs.
    [[nodiscard]] std::optional<std::string> StartOn(IAudioOutput& output, const AudioOutputStream& stream);
    void CloseOutput() noexcept;

    // Declared first, so the outputs let go of their COM objects before the thread leaves the apartment. A thread
    // that is in another model already keeps it.
    ComApartment apartment_;
    AudioOutputFactory outputs_;
    // Shared with nobody: clips, voices and buses observe it (weak_ptr) to know whether the backend still stands.
    std::shared_ptr<MixerCore> core_;
    AudioMixerClockEstimator clock_;
    AudioStreamHandover handover_;
    // Frames the changes of stream skipped, and frames of silence they waited, until Update writes them to the
    // engine record; written by the output's thread.
    std::atomic<std::uint64_t> handoverFrames_{};
    std::atomic<std::uint64_t> heldFrames_{};
    // Frames of the wait that is going on, and whether it answers a shift within the stream; the output's thread's,
    // and set anew while no stream renders.
    std::uint64_t waitedFrames_{};
    bool waitIsShift_{};
    // How often the device moved the sound while the stream played and by how many frames the timeline skipped and
    // waited for it, until Update writes them to the engine record; written by the output's thread.
    std::atomic<std::uint64_t> shifts_{};
    std::atomic<std::uint64_t> shiftSkippedFrames_{};
    std::atomic<std::uint64_t> shiftHeldFrames_{};
    // Shifts on the stream that plays, for the record.
    std::uint64_t streamShifts_{};
    // The latency of the block mixed last; written by the output's thread.
    std::atomic<std::uint32_t> latencyFrames_{};
    // How often an output had nothing to play between its own blocks since the last Update, and the frames skipped
    // for it; written by the output's thread.
    std::atomic<std::uint32_t> standstills_{};
    std::atomic<std::uint64_t> standstillFrames_{};
    // QPC time of the last note of them in the engine record.
    std::int64_t standstillRecordTicks_{};
    // The output that plays; null only when not even NoSound opened.
    std::unique_ptr<IAudioOutput> output_;
    // The device output while NoSound stands in for it: closed, kept for its device list and its notifications.
    std::unique_ptr<IAudioOutput> waiting_;
    // QPC time at which NoSound stood in, and how many of the tries shortly after were made.
    std::int64_t standInTicks_{};
    std::size_t standInTries_{};
    AudioOutputStream stream_{};
    // The name of the device that plays; empty on an output without devices.
    std::string device_;
    // The device the Client chose, by name; empty follows the system's default.
    std::optional<std::string> chosenDevice_;
    AudioOutputBackend requested_{AudioOutputBackend::Automatic};
    AudioOutputBackend active_{AudioOutputBackend::NoSound};
    std::optional<int> requestedRate_;
    std::uint32_t bufferLength_{};
    int bufferCount_{};
    IAudioMixObserver* observer_{}; // style-allow(raw-pointer-member): borrowed from AudioConfig, which outlives the audio system
    // The devices of DeviceOutput as last read; empty without a device output.
    std::vector<AudioDeviceInfo> devices_;
    std::vector<std::string> records_;
};
} // namespace PhantomCore

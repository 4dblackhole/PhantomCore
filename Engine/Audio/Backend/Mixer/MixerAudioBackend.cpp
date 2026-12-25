#include "Backend/Mixer/MixerAudioBackend.h"
#include "Output/Wasapi/WasapiSharedOutput.h"

#include <algorithm>
#include <array>
#include <utility>

#include <Windows.h>
#include <objbase.h>

namespace PhantomCore
{
namespace
{
    constexpr int LowestSampleRate = 8000;
    constexpr int HighestSampleRate = 192000;
    constexpr double MillisecondsPerSecond = 1000.0;
    // The model of the engine's main thread, so entering it here never stands in the way of the engine entering it.
    constexpr unsigned long ClientApartment = COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE;
    // When the waiting device output is tried again after NoSound stood in, without a change of the device list.
    constexpr std::array<int, 3> StandInRetryMilliseconds{500, 1500, 4000};

    [[nodiscard]] std::optional<std::string> CheckSampleRate(const std::optional<int> sampleRate)
    {
        if (!sampleRate)
            return std::nullopt;
        if (*sampleRate < LowestSampleRate || *sampleRate > HighestSampleRate)
            return "Sample rate must be 8000..192000 Hz.";
        return std::nullopt;
    }

    // Automatic is the best device output there is.
    [[nodiscard]] AudioOutputBackend Resolve(const AudioOutputBackend kind) noexcept
    {
        return kind == AudioOutputBackend::Automatic ? AudioOutputBackend::Wasapi : kind;
    }

    [[nodiscard]] bool HasDevices(const AudioOutputBackend kind) noexcept
    {
        return kind == AudioOutputBackend::Wasapi || kind == AudioOutputBackend::Asio;
    }

    [[nodiscard]] std::string_view NameOf(const AudioOutputBackend kind) noexcept
    {
        if (kind == AudioOutputBackend::Wasapi)
            return "WASAPI";
        if (kind == AudioOutputBackend::Asio)
            return "ASIO";
        if (kind == AudioOutputBackend::NoSound)
            return "NoSound";
        return kind == AudioOutputBackend::Offline ? "Offline" : "Automatic";
    }

    [[nodiscard]] std::int64_t TicksNow() noexcept
    {
        LARGE_INTEGER ticks{};
        QueryPerformanceCounter(&ticks);
        return ticks.QuadPart;
    }

    [[nodiscard]] std::int64_t TicksPerSecond() noexcept
    {
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        return frequency.QuadPart;
    }

    struct Opened
    {
        AudioOutputStream stream;
        // The name of the device that opened; empty on an output without devices.
        std::string device;
    };

    // Opens a closed or stopped output on the named device (empty: the default one) without starting it. A rate
    // given is binding: a stream at another rate is closed again.
    [[nodiscard]] std::variant<Opened, std::string> OpenOn(IAudioOutput& output, const std::optional<std::string>& device,
                                                           const std::optional<int> sampleRate, const std::uint32_t blockFrames)
    {
        AudioOutputRequest request{.deviceIndex = std::nullopt, .sampleRate = sampleRate, .blockFrames = blockFrames};
        std::vector<AudioDeviceInfo> devices;
        if (HasDevices(output.Kind()))
        {
            std::variant<std::vector<AudioDeviceInfo>, std::string> listed = output.Devices();
            if (std::string* const reason = std::get_if<std::string>(&listed))
                return std::move(*reason);
            devices = std::move(std::get<std::vector<AudioDeviceInfo>>(listed));
        }
        if (device && HasDevices(output.Kind()))
        {
            const auto found = std::ranges::find(devices, *device, &AudioDeviceInfo::name);
            if (found == devices.end())
                return "The audio device " + *device + " is not there.";
            request.deviceIndex = found->driverIndex;
        }

        std::variant<AudioOutputStream, std::string> opened = output.Open(request);
        if (std::string* const reason = std::get_if<std::string>(&opened))
            return std::move(*reason);
        const AudioOutputStream stream = std::get<AudioOutputStream>(opened);
        if (sampleRate && stream.sampleRate != *sampleRate)
        {
            output.Close();
            return "The output opened at " + std::to_string(stream.sampleRate) + " Hz, not the " + std::to_string(*sampleRate) +
                   " Hz it was asked for.";
        }
        const auto playing = std::ranges::find(devices, stream.deviceIndex.value_or(-1), &AudioDeviceInfo::driverIndex);
        return Opened{stream, playing != devices.end() ? playing->name : std::string{}};
    }
}

std::unique_ptr<IAudioOutput> CreateEngineAudioOutput(const AudioOutputBackend kind)
{
    if (kind == AudioOutputBackend::Offline)
        return CreateOfflineAudioOutput();
    if (kind == AudioOutputBackend::NoSound)
        return CreateNoSoundAudioOutput();
    if (kind == AudioOutputBackend::Wasapi)
        return std::make_unique<WasapiSharedOutput>();
    return nullptr;
}

MixerAudioBackend::MixerAudioBackend(AudioOutputFactory outputs)
    : apartment_(ComApartment::TryEnter(ClientApartment)), outputs_(std::move(outputs))
{
}

MixerAudioBackend::~MixerAudioBackend()
{
    Shutdown();
}

std::optional<std::string> MixerAudioBackend::Initialize(const AudioConfig& config)
{
    Shutdown();
    if (std::optional<std::string> invalid = CheckSampleRate(config.sampleRate))
        return invalid;
    if (config.dspBufferLength == 0 || config.dspBufferCount <= 0)
        return "DSP buffer length and count must be positive.";

    core_ = std::make_shared<MixerCore>(
        AudioMixerLimits{.voices = static_cast<std::uint32_t>(std::max(config.maxVirtualChannels, 1))});
    requested_ = config.preferredBackend;
    requestedRate_ = config.sampleRate;
    bufferLength_ = config.dspBufferLength;
    bufferCount_ = config.dspBufferCount;
    observer_ = config.mixObserver;

    std::optional<std::string> failed = Use(config.preferredBackend, RateToKeep(), bufferLength_);
    RefreshDevices();
    // As the FMOD backend does: the default device first, then the one asked for, by its place in the list.
    if (!failed && config.driverIndex)
        failed = SetOutputDriver(*config.driverIndex);
    if (failed)
        Shutdown();
    else
        RecordStream();
    return failed;
}

void MixerAudioBackend::Update()
{
    if (core_ == nullptr)
        return;
    if (output_ != nullptr)
    {
        const AudioOutputChanges changes = output_->Update();
        if (changes.lost)
            Recover(*changes.lost);
        else if (changes.devicesChanged)
            FollowDevices();
    }
    const bool devicesChanged = waiting_ != nullptr && waiting_->Update().devicesChanged;
    if (waiting_ != nullptr && (devicesChanged || RetryDue()))
        ReturnToDevice();

    RecordStandstills();
    if (const std::uint64_t skipped = handoverFrames_.exchange(0, std::memory_order_relaxed); skipped != 0)
        records_.push_back("audio: " + std::to_string(skipped) + " frames passed while the output changed; the timeline moved on by them");
    const std::uint64_t held = heldFrames_.exchange(0, std::memory_order_relaxed);
    if (held != 0)
        records_.push_back("audio: the new output was " + std::to_string(held) + " frames early; it played silence while the timeline waited");
    const std::uint64_t shiftHeld = RecordShifts();
    // The clock stood still for a while that the estimator's history knows nothing of: it would run ahead by the
    // wait for as long as it remembers the blocks before.
    if (held + shiftHeld != 0)
        clock_.Reset(stream_.sampleRate, TicksPerSecond());
    core_->Collect();
}

// What the output's thread made up for because the device moved the sound while the stream played. Returns the
// frames the timeline waited.
std::uint64_t MixerAudioBackend::RecordShifts()
{
    const std::uint64_t shifts = shifts_.exchange(0, std::memory_order_relaxed);
    const std::uint64_t skipped = shiftSkippedFrames_.exchange(0, std::memory_order_relaxed);
    const std::uint64_t held = shiftHeldFrames_.exchange(0, std::memory_order_relaxed);
    streamShifts_ += shifts;
    if (skipped != 0)
        records_.push_back("audio: the output began to play " + std::to_string(skipped) + " frames later; the timeline skipped them (" +
                           std::to_string(streamShifts_) + " shifts on this stream)");
    if (held != 0)
        records_.push_back("audio: the output began to play " + std::to_string(held) + " frames earlier; it played silence while the timeline waited (" +
                           std::to_string(streamShifts_) + " shifts on this stream)");
    return held;
}

void MixerAudioBackend::RecordStandstills()
{
    if (standstills_.load(std::memory_order_relaxed) == 0)
        return;
    // One line a second at most, however often the device runs out.
    const std::int64_t now = TicksNow();
    if (now - standstillRecordTicks_ < TicksPerSecond())
        return;
    standstillRecordTicks_ = now;
    const std::uint32_t standstills = standstills_.exchange(0, std::memory_order_relaxed);
    const std::uint64_t frames = standstillFrames_.exchange(0, std::memory_order_relaxed);
    records_.push_back("audio: the output had nothing to play " + std::to_string(standstills) + " times; " + std::to_string(frames) +
                       " frames were skipped on the timeline");
}

void MixerAudioBackend::Recover(const std::string& reason)
{
    records_.push_back("audio: the output" + (device_.empty() ? std::string{} : " device " + device_) + " was lost (" + reason + ")");
    output_->Stop();
    ForgetChoiceIfGone();
    if (const std::optional<std::string> failed = OpenAndStart(*output_, chosenDevice_, RateToKeep(), bufferLength_))
        StandIn(*failed);
    RefreshDevices();
    RecordStream();
}

void MixerAudioBackend::FollowDevices()
{
    ForgetChoiceIfGone();
    std::variant<std::vector<AudioDeviceInfo>, std::string> listed = output_->Devices();
    if (const std::string* const reason = std::get_if<std::string>(&listed))
    {
        records_.push_back("audio: the output devices changed and could not be read: " + *reason);
        return;
    }
    const std::vector<AudioDeviceInfo>& devices = std::get<std::vector<AudioDeviceInfo>>(listed);
    // The device that should play now: the chosen one, else the system's default, which is first in the list.
    const std::string wanted = chosenDevice_.value_or(devices.empty() ? device_ : devices.front().name);
    if (wanted == device_)
    {
        RefreshDevices();
        records_.push_back("audio: the output devices changed, " + std::to_string(devices_.size()) + " devices; still playing on " + device_);
        return;
    }
    if (const std::optional<std::string> failed = Reopen(RateToKeep(), bufferLength_))
        records_.push_back("audio: the output devices changed; " + wanted + " did not open (" + *failed + ")");
    RefreshDevices();
    RecordStream();
}

void MixerAudioBackend::ReturnToDevice()
{
    ForgetChoiceIfGone();
    if (Use(requested_, RateToKeep(), bufferLength_))
        return;
    RefreshDevices();
    RecordStream();
}

bool MixerAudioBackend::RetryDue() noexcept
{
    if (standInTries_ >= StandInRetryMilliseconds.size())
        return false;
    const std::int64_t waited = (TicksNow() - standInTicks_) * static_cast<std::int64_t>(MillisecondsPerSecond) / TicksPerSecond();
    if (waited < StandInRetryMilliseconds[standInTries_])
        return false;
    ++standInTries_;
    return true;
}

void MixerAudioBackend::ForgetChoiceIfGone()
{
    IAudioOutput* const source = DeviceOutput();
    if (!chosenDevice_ || source == nullptr)
        return;
    const std::variant<std::vector<AudioDeviceInfo>, std::string> listed = source->Devices();
    const std::vector<AudioDeviceInfo>* const devices = std::get_if<std::vector<AudioDeviceInfo>>(&listed);
    if (devices == nullptr || std::ranges::find(*devices, *chosenDevice_, &AudioDeviceInfo::name) != devices->end())
        return;
    records_.push_back("audio: the chosen output device " + *chosenDevice_ + " is gone; the system's default device is used");
    chosenDevice_.reset();
}

void MixerAudioBackend::RefreshDevices()
{
    devices_.clear();
    IAudioOutput* const source = DeviceOutput();
    if (source == nullptr)
        return;
    std::variant<std::vector<AudioDeviceInfo>, std::string> listed = source->Devices();
    if (const std::string* const reason = std::get_if<std::string>(&listed))
    {
        records_.push_back("audio: the output devices could not be read: " + *reason);
        return;
    }
    devices_ = std::move(std::get<std::vector<AudioDeviceInfo>>(listed));
    // The device in use may have moved in the list.
    const auto playing = std::ranges::find(devices_, device_, &AudioDeviceInfo::name);
    if (source == output_.get() && playing != devices_.end())
        stream_.deviceIndex = playing->driverIndex;
}

void MixerAudioBackend::RecordStream()
{
    if (output_ == nullptr || !HasDevices(output_->Kind()))
        return;
    std::string line = "audio: playing on " + device_ + " at " + std::to_string(stream_.sampleRate) + " Hz, blocks of " +
                       std::to_string(stream_.blockFrames) + " frames, a buffer of " + std::to_string(stream_.bufferFrames) + " frames";
    const auto playing = std::ranges::find(devices_, device_, &AudioDeviceInfo::name);
    if (playing != devices_.end() && playing->sampleRate != stream_.sampleRate)
        line += " (the device runs at " + std::to_string(playing->sampleRate) + " Hz; the output converts)";
    records_.push_back(std::move(line));
}

IAudioOutput* MixerAudioBackend::DeviceOutput() const noexcept
{
    if (output_ != nullptr && HasDevices(output_->Kind()))
        return output_.get();
    return waiting_.get();
}

void MixerAudioBackend::Shutdown() noexcept
{
    CloseOutput();
    core_.reset();
    observer_ = nullptr;
}

std::vector<std::string> MixerAudioBackend::TakeRecords()
{
    return std::exchange(records_, {});
}

std::string_view MixerAudioBackend::Name() const noexcept
{
    return "Mixer";
}

AudioOutputBackend MixerAudioBackend::RequestedOutput() const noexcept
{
    return requested_;
}

AudioOutputBackend MixerAudioBackend::ActiveOutput() const noexcept
{
    return active_;
}

std::optional<std::string> MixerAudioBackend::SetOutputBackend(const AudioOutputBackend backend)
{
    if (core_ == nullptr)
        return std::string(MixerBackendGoneMessage);
    // The kind that plays already (Automatic and the output it stands for are one) is only noted as the request.
    if (Resolve(backend) == active_ && waiting_ == nullptr)
    {
        requested_ = backend;
        return std::nullopt;
    }
    std::optional<std::string> failed = Use(backend, RateToKeep(), bufferLength_);
    if (failed)
        return failed;
    requested_ = backend;
    RefreshDevices();
    RecordStream();
    return std::nullopt;
}

int MixerAudioBackend::DriverCount() const noexcept
{
    return static_cast<int>(devices_.size());
}

const std::vector<AudioDeviceInfo>& MixerAudioBackend::OutputDrivers() const noexcept
{
    return devices_;
}

std::optional<int> MixerAudioBackend::ActiveDriverIndex() const noexcept
{
    return stream_.deviceIndex;
}

std::optional<std::string> MixerAudioBackend::SetOutputDriver(const int driverIndex)
{
    if (core_ == nullptr)
        return std::string(MixerBackendGoneMessage);
    if (devices_.empty())
        return "This output has no devices to choose from.";
    if (driverIndex < 0 || static_cast<std::size_t>(driverIndex) >= devices_.size())
        return "There is no output device " + std::to_string(driverIndex) + ".";
    std::string name = devices_[static_cast<std::size_t>(driverIndex)].name;
    if (DeviceOutput() == output_.get() && name == device_)
    {
        // It plays already; from now on it is the chosen one and no longer follows the system's default.
        chosenDevice_ = std::move(name);
        return std::nullopt;
    }
    std::optional<std::string> previous = std::exchange(chosenDevice_, std::move(name));
    std::optional<std::string> failed = waiting_ != nullptr ? Use(requested_, RateToKeep(), bufferLength_)
                                                            : Reopen(RateToKeep(), bufferLength_);
    if (failed)
        chosenDevice_ = std::move(previous);
    RefreshDevices();
    RecordStream();
    return failed;
}

std::optional<int> MixerAudioBackend::RequestedSampleRate() const noexcept
{
    return requestedRate_;
}

int MixerAudioBackend::SampleRate() const noexcept
{
    return stream_.sampleRate;
}

std::uint32_t MixerAudioBackend::DspBufferLength() const noexcept
{
    return stream_.blockFrames;
}

int MixerAudioBackend::DspBufferCount() const noexcept
{
    return bufferCount_;
}

double MixerAudioBackend::EstimatedDspLatencyMilliseconds() const noexcept
{
    if (stream_.sampleRate <= 0)
        return 0.0;
    return static_cast<double>(stream_.bufferFrames) * MillisecondsPerSecond / static_cast<double>(stream_.sampleRate);
}

std::optional<std::string> MixerAudioBackend::SetSampleRate(const int sampleRate)
{
    if (core_ == nullptr)
        return std::string(MixerBackendGoneMessage);
    if (std::optional<std::string> invalid = CheckSampleRate(sampleRate))
        return invalid;
    std::optional<std::string> failed = Apply(sampleRate, bufferLength_);
    if (failed)
        return failed;
    requestedRate_ = sampleRate;
    RefreshDevices();
    RecordStream();
    return std::nullopt;
}

std::optional<std::string> MixerAudioBackend::SetDspBufferSize(const std::uint32_t bufferLength, const int bufferCount)
{
    if (core_ == nullptr)
        return std::string(MixerBackendGoneMessage);
    if (bufferLength == 0 || bufferCount <= 0)
        return "DSP buffer length and count must be positive.";
    // Reopen goes back to the length that played when the new one does not open, so it is set only afterwards.
    std::optional<std::string> failed = Apply(RateToKeep(), bufferLength);
    if (failed)
        return failed;
    bufferLength_ = bufferLength;
    bufferCount_ = bufferCount;
    RefreshDevices();
    RecordStream();
    return std::nullopt;
}

std::uint64_t MixerAudioBackend::DspClock() const noexcept
{
    return core_ != nullptr ? core_->Mixer().Clock() : 0;
}

AudioMixerClockEstimate MixerAudioBackend::EstimateDspClock(const std::int64_t performanceCounterTicks) noexcept
{
    return clock_.Estimate(performanceCounterTicks, DspClock());
}

std::uint32_t MixerAudioBackend::OutputLatencyFrames() const noexcept
{
    return latencyFrames_.load(std::memory_order_relaxed);
}

std::variant<std::unique_ptr<IAudioBusBackend>, std::string> MixerAudioBackend::CreateBus(
    const std::string_view name, IAudioBusBackend* const parent)
{
    if (core_ == nullptr)
        return std::string(MixerBackendGoneMessage);
    std::variant<MixerBusId, std::string> created = core_->Mixer().CreateBus(MixerBusIdOf(parent));
    if (std::string* const reason = std::get_if<std::string>(&created))
        return std::move(*reason);
    return std::make_unique<MixerBus>(core_, std::string(name), std::get<MixerBusId>(created));
}

void MixerAudioBackend::Render(const AudioOutputBlock& block) noexcept
{
    AudioMixer& mixer = core_->Mixer();
    if (block.skippedFrames != 0)
    {
        standstills_.fetch_add(1, std::memory_order_relaxed);
        standstillFrames_.fetch_add(block.skippedFrames, std::memory_order_relaxed);
    }
    const AudioStreamJoin join = handover_.Take(block, mixer.Clock());
    waitIsShift_ = join.shifted || (waitIsShift_ && waitedFrames_ != 0);
    if (join.shifted)
        shifts_.fetch_add(1, std::memory_order_relaxed);
    if (join.skippedFrames > block.skippedFrames)
        (join.shifted ? shiftSkippedFrames_ : handoverFrames_).fetch_add(join.skippedFrames - block.skippedFrames, std::memory_order_relaxed);
    // A wait is told once it is over, as one.
    waitedFrames_ += join.heldFrames;
    if (join.heldFrames < block.frames && waitedFrames_ != 0)
    {
        (waitIsShift_ ? shiftHeldFrames_ : heldFrames_).fetch_add(waitedFrames_, std::memory_order_relaxed);
        waitedFrames_ = 0;
    }

    // While the timeline waits for its time the device gets silence and the clock stands still.
    const std::size_t heldSamples = static_cast<std::size_t>(join.heldFrames) * AudioOutputChannels;
    std::fill_n(block.samples.begin(), heldSamples, 0.0F);
    if (join.heldFrames < block.frames)
    {
        AudioOutputBlock timed = block;
        timed.samples = block.samples.subspan(heldSamples);
        timed.frames = block.frames - join.heldFrames;
        timed.skippedFrames = join.skippedFrames;
        timed.latencyFrames = block.latencyFrames + join.heldFrames;
        mixer.Render(timed);
        clock_.RecordMixedBlock(block.performanceCounterTicks, mixer.Clock());
    }
    latencyFrames_.store(block.latencyFrames, std::memory_order_relaxed);
    if (observer_ != nullptr)
        observer_->OnMixed(block.samples, AudioOutputChannels);
}

std::optional<std::string> MixerAudioBackend::Use(const AudioOutputBackend requested, const std::optional<int> sampleRate,
                                                  const std::uint32_t blockFrames)
{
    const AudioOutputBackend kind = Resolve(requested);
    if (output_ != nullptr && output_->Kind() == kind)
    {
        // The Client asks for the kind that stands in: nothing waits for a device any longer.
        waiting_.reset();
        return Reopen(sampleRate, blockFrames);
    }

    const bool waited = waiting_ != nullptr && waiting_->Kind() == kind;
    std::unique_ptr<IAudioOutput> next = waited ? std::move(waiting_) : outputs_(kind);
    if (next == nullptr)
        return "The mixer backend has no " + std::string(NameOf(kind)) + " output.";
    if (std::optional<std::string> failed = TakeOver(*next, sampleRate, blockFrames))
    {
        if (waited)
            waiting_ = std::move(next);
        return failed;
    }
    if (output_ != nullptr)
        output_->Close();
    output_ = std::move(next);
    // Nothing waits for a device once the Client's kind of output plays.
    waiting_.reset();
    return std::nullopt;
}

std::optional<std::string> MixerAudioBackend::TakeOver(IAudioOutput& next, const std::optional<int> sampleRate,
                                                       const std::uint32_t blockFrames)
{
    std::variant<Opened, std::string> opened = OpenOn(next, chosenDevice_, sampleRate, blockFrames);
    if (std::string* const reason = std::get_if<std::string>(&opened))
        return std::move(*reason);
    Opened& made = std::get<Opened>(opened);
    if (output_ != nullptr)
        output_->Stop();
    if (std::optional<std::string> failed = StartOn(next, made.stream))
    {
        next.Close();
        // Back to the output that was in use; it started on this stream before, so the result needs no second report.
        if (output_ != nullptr)
            static_cast<void>(StartOn(*output_, stream_));
        return failed;
    }
    stream_ = made.stream;
    device_ = std::move(made.device);
    active_ = next.Kind();
    return std::nullopt;
}

std::optional<std::string> MixerAudioBackend::Reopen(const std::optional<int> sampleRate, const std::uint32_t blockFrames)
{
    if (output_ == nullptr)
        return "No output is open.";
    const std::optional<std::string> played = device_.empty() ? std::nullopt : std::optional<std::string>(device_);
    const int rateThatPlayed = stream_.sampleRate;
    output_->Stop();
    std::optional<std::string> failed = OpenAndStart(*output_, chosenDevice_, sampleRate, blockFrames);
    if (!failed)
        return std::nullopt;
    if (const std::optional<std::string> goneToo = OpenAndStart(*output_, played, rateThatPlayed, bufferLength_))
        StandIn(*goneToo);
    return failed;
}

std::optional<std::string> MixerAudioBackend::Apply(const std::optional<int> sampleRate, const std::uint32_t blockFrames)
{
    if (waiting_ != nullptr && !Use(requested_, sampleRate, blockFrames))
        return std::nullopt;
    return Reopen(sampleRate, blockFrames);
}

std::optional<std::string> MixerAudioBackend::OpenAndStart(IAudioOutput& output, const std::optional<std::string>& device,
                                                           const std::optional<int> sampleRate, const std::uint32_t blockFrames)
{
    std::variant<Opened, std::string> opened = OpenOn(output, device, sampleRate, blockFrames);
    if (std::string* const reason = std::get_if<std::string>(&opened))
        return std::move(*reason);
    Opened& made = std::get<Opened>(opened);
    if (std::optional<std::string> failed = StartOn(output, made.stream))
    {
        output.Close();
        return failed;
    }
    stream_ = made.stream;
    device_ = std::move(made.device);
    active_ = output.Kind();
    return std::nullopt;
}

void MixerAudioBackend::StandIn(const std::string& reason)
{
    records_.push_back("audio: no output opened (" + reason + "); the sound is mixed unheard until one does");
    std::unique_ptr<IAudioOutput> closed = std::move(output_);
    if (HasDevices(closed->Kind()))
        waiting_ = std::move(closed);
    standInTicks_ = TicksNow();
    standInTries_ = 0;
    stream_ = AudioOutputStream{};
    device_.clear();
    active_ = AudioOutputBackend::NoSound;
    latencyFrames_.store(0, std::memory_order_relaxed);

    output_ = outputs_(AudioOutputBackend::NoSound);
    if (output_ == nullptr)
    {
        records_.push_back("audio: there is no NoSound output to stand in; nothing is mixed");
        return;
    }
    if (const std::optional<std::string> failed = OpenAndStart(*output_, std::nullopt, RateToKeep(), bufferLength_))
    {
        records_.push_back("audio: the NoSound output did not open either (" + *failed + "); nothing is mixed");
        output_.reset();
    }
}

std::optional<std::string> MixerAudioBackend::StartOn(IAudioOutput& output, const AudioOutputStream& stream)
{
    AudioMixer& mixer = core_->Mixer();
    if (mixer.SampleRate() != stream.sampleRate)
    {
        mixer.Configure(stream.sampleRate);
        handover_.Forget();
    }
    const std::int64_t ticksPerSecond = TicksPerSecond();
    clock_.Reset(stream.sampleRate, ticksPerSecond);
    handover_.Begin(stream.sampleRate, ticksPerSecond, stream.realTime);
    waitedFrames_ = 0;
    waitIsShift_ = false;
    streamShifts_ = 0;
    return output.Start(*this);
}

std::optional<int> MixerAudioBackend::RateToKeep() const noexcept
{
    const AudioMixer& mixer = core_->Mixer();
    return mixer.LiveVoices() > 0 ? std::optional<int>(mixer.SampleRate()) : requestedRate_;
}

void MixerAudioBackend::CloseOutput() noexcept
{
    if (output_ != nullptr)
    {
        output_->Stop();
        output_->Close();
    }
    output_.reset();
    waiting_.reset();
    devices_.clear();
    device_.clear();
    chosenDevice_.reset();
    stream_ = AudioOutputStream{};
    active_ = AudioOutputBackend::NoSound;
    latencyFrames_.store(0, std::memory_order_relaxed);
    handover_.Forget();
}

std::unique_ptr<IAudioBackend> CreateMixerAudioBackend()
{
    return std::make_unique<MixerAudioBackend>(&CreateEngineAudioOutput);
}

std::unique_ptr<IAudioBackend> CreateMixerAudioBackendWith(AudioOutputFactory outputs)
{
    return std::make_unique<MixerAudioBackend>(std::move(outputs));
}
} // namespace PhantomCore

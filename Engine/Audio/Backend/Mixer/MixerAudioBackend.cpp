#include "Backend/Mixer/MixerAudioBackend.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

#include <Windows.h>

namespace PhantomCore
{
namespace
{
    constexpr int LowestSampleRate = 8000;
    constexpr int HighestSampleRate = 192000;
    constexpr double MillisecondsPerSecond = 1000.0;

    // Null for the outputs this backend does not have yet (the device outputs).
    [[nodiscard]] std::unique_ptr<IAudioOutput> CreateOutput(const AudioOutputBackend kind)
    {
        if (kind == AudioOutputBackend::Offline)
            return CreateOfflineAudioOutput();
        if (kind == AudioOutputBackend::NoSound)
            return CreateNoSoundAudioOutput();
        return nullptr;
    }

    [[nodiscard]] std::optional<std::string> CheckSampleRate(const std::optional<int> sampleRate)
    {
        if (!sampleRate)
            return std::nullopt;
        if (*sampleRate < LowestSampleRate || *sampleRate > HighestSampleRate)
            return "Sample rate must be 8000..192000 Hz.";
        return std::nullopt;
    }
}

MixerAudioBackend::MixerAudioBackend() = default;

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
    if (!std::isfinite(config.streamBlockSeconds) || config.streamBlockSeconds <= 0)
        return "The length of a stream block must be positive.";

    core_ = std::make_shared<MixerCore>(
        AudioMixerLimits{.voices = static_cast<std::uint32_t>(std::max(config.maxVirtualChannels, 1))},
        config.streamBlockSeconds);
    requested_ = config.preferredBackend;
    requestedRate_ = config.sampleRate;
    bufferLength_ = config.dspBufferLength;
    bufferCount_ = config.dspBufferCount;
    observer_ = config.mixObserver;

    std::optional<std::string> failed = Open(config.preferredBackend, RateToKeep(), bufferLength_);
    if (failed)
        Shutdown();
    return failed;
}

void MixerAudioBackend::Update()
{
    if (output_ == nullptr)
        return;
    if (!stream_.realTime)
        core_->WaitForWindows();
    // Deviceless outputs are never lost; reopening a lost device belongs to the outputs that have one.
    AudioOutputChanges changes = output_->Update();
    if (changes.lost)
        records_.push_back("audio: the output was lost: " + *changes.lost);
    if (const std::uint64_t skipped = handoverFrames_.exchange(0, std::memory_order_relaxed); skipped != 0)
        records_.push_back("audio: " + std::to_string(skipped) + " frames passed while the output changed; the timeline moved on by them");
    core_->Collect();
}

void MixerAudioBackend::Shutdown() noexcept
{
    CloseOutput();
    core_.reset();
    observer_ = nullptr;
}

std::vector<std::string> MixerAudioBackend::TakeRecords()
{
    std::vector<std::string> records = std::exchange(records_, {});
    if (core_ != nullptr)
        std::ranges::move(core_->TakeRecords(), std::back_inserter(records));
    return records;
}

void MixerAudioBackend::FinishReleases()
{
    if (core_ != nullptr)
        core_->FinishReleases();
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
    if (backend == requested_ && backend == active_)
        return std::nullopt;
    std::optional<std::string> failed = Open(backend, RateToKeep(), bufferLength_);
    if (!failed)
        requested_ = backend;
    return failed;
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
    static_cast<void>(driverIndex);
    return "This output has no devices to choose from.";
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
    std::optional<std::string> failed = Open(active_, sampleRate, bufferLength_);
    if (!failed)
        requestedRate_ = sampleRate;
    return failed;
}

std::optional<std::string> MixerAudioBackend::SetDspBufferSize(const std::uint32_t bufferLength, const int bufferCount)
{
    if (core_ == nullptr)
        return std::string(MixerBackendGoneMessage);
    if (bufferLength == 0 || bufferCount <= 0)
        return "DSP buffer length and count must be positive.";
    std::optional<std::string> failed = Open(active_, RateToKeep(), bufferLength);
    if (failed)
        return failed;
    bufferLength_ = bufferLength;
    bufferCount_ = bufferCount;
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
    AudioOutputBlock timed = block;
    if (const std::uint64_t passed = handover_.Take(block); passed != 0)
    {
        timed.skippedFrames += passed;
        handoverFrames_.store(passed, std::memory_order_relaxed);
    }
    mixer.Render(timed);
    clock_.RecordMixedBlock(block.performanceCounterTicks, mixer.Clock());
    latencyFrames_.store(block.latencyFrames, std::memory_order_relaxed);
    if (observer_ != nullptr)
        observer_->OnMixed(block.samples, AudioOutputChannels);
}

std::optional<std::string> MixerAudioBackend::Open(const AudioOutputBackend kind, const std::optional<int> sampleRate,
                                                   const std::uint32_t blockFrames)
{
    std::unique_ptr<IAudioOutput> output = CreateOutput(kind);
    if (output == nullptr)
        return "The mixer backend has only the Offline and NoSound outputs.";
    std::variant<AudioOutputStream, std::string> opened = output->Open(
        AudioOutputRequest{.deviceIndex = std::nullopt, .sampleRate = sampleRate, .blockFrames = blockFrames});
    if (std::string* const reason = std::get_if<std::string>(&opened))
        return std::move(*reason);
    const AudioOutputStream stream = std::get<AudioOutputStream>(opened);
    if (sampleRate && stream.sampleRate != *sampleRate)
    {
        output->Close();
        return "The output opened at " + std::to_string(stream.sampleRate) + " Hz, not the " + std::to_string(*sampleRate) +
               " Hz it was asked for.";
    }

    if (output_ != nullptr)
        output_->Stop();
    if (std::optional<std::string> failed = StartOn(*output, stream))
    {
        output->Close();
        // Back to the output that was in use; it started on this stream before, so the result needs no second report.
        if (output_ != nullptr)
            static_cast<void>(StartOn(*output_, stream_));
        return failed;
    }
    if (output_ != nullptr)
        output_->Close();
    output_ = std::move(output);
    stream_ = stream;
    active_ = kind;
    return std::nullopt;
}

std::optional<std::string> MixerAudioBackend::StartOn(IAudioOutput& output, const AudioOutputStream& stream)
{
    AudioMixer& mixer = core_->Mixer();
    if (mixer.SampleRate() != stream.sampleRate)
    {
        mixer.Configure(stream.sampleRate);
        handover_.Forget();
    }
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    clock_.Reset(stream.sampleRate, frequency.QuadPart);
    handover_.Begin(stream.sampleRate, frequency.QuadPart, stream.realTime);
    return output.Start(*this);
}

std::optional<int> MixerAudioBackend::RateToKeep() const noexcept
{
    const AudioMixer& mixer = core_->Mixer();
    return mixer.LiveVoices() > 0 ? std::optional<int>(mixer.SampleRate()) : requestedRate_;
}

void MixerAudioBackend::CloseOutput() noexcept
{
    if (output_ == nullptr)
        return;
    output_->Stop();
    output_->Close();
    output_.reset();
    stream_ = AudioOutputStream{};
    latencyFrames_.store(0, std::memory_order_relaxed);
    handover_.Forget();
}

std::unique_ptr<IAudioBackend> CreateMixerAudioBackend()
{
    return std::make_unique<MixerAudioBackend>();
}
} // namespace PhantomCore

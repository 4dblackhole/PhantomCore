#include "Backend/PhantomAudio/PhantomAudioBackend.h"

#include "Contract/ContractFailure.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <span>
#include <utility>

namespace PhantomCore
{
namespace
{
    constexpr double MillisecondsPerSecond = 1000.0;
    constexpr const char* BufferCountMessage = "DSP buffer count must be positive.";
    // The library's own block is asked for by the same number as the engine's own buffer length.
    static_assert(AudioOwnDspBufferLength == PhantomAudio::DeviceBlock);

    // The engine's kinds of output and the library's are the same list.
    [[nodiscard]] constexpr bool SameKind(const AudioOutputBackend engine, const PhantomAudio::OutputKind library) noexcept
    {
        return static_cast<int>(engine) == static_cast<int>(library);
    }
    static_assert(SameKind(AudioOutputBackend::Automatic, PhantomAudio::OutputKind::Automatic));
    static_assert(SameKind(AudioOutputBackend::Wasapi, PhantomAudio::OutputKind::Wasapi));
    static_assert(SameKind(AudioOutputBackend::Asio, PhantomAudio::OutputKind::Asio));
    static_assert(SameKind(AudioOutputBackend::NoSound, PhantomAudio::OutputKind::NoSound));
    static_assert(SameKind(AudioOutputBackend::Offline, PhantomAudio::OutputKind::Offline));
    static_assert(SameKind(AudioOutputBackend::WasapiExclusive, PhantomAudio::OutputKind::WasapiExclusive));

    [[nodiscard]] constexpr PhantomAudio::OutputKind KindOf(const AudioOutputBackend backend) noexcept
    {
        return static_cast<PhantomAudio::OutputKind>(backend);
    }

    [[nodiscard]] constexpr AudioOutputBackend BackendOf(const PhantomAudio::OutputKind kind) noexcept
    {
        return static_cast<AudioOutputBackend>(kind);
    }

    [[nodiscard]] std::int64_t TicksPerSecond() noexcept
    {
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        return frequency.QuadPart;
    }

    [[nodiscard]] bool Same(const AudioDeviceInfo& known, const PhantomAudio::DeviceInfo& read) noexcept
    {
        if (known.backend != BackendOf(read.kind) || known.name != read.name)
            return false;
        return known.sampleRate == read.sampleRate && known.speakerChannels == read.channels;
    }

    void AddRecord(void* const records, const char* const record)
    {
        static_cast<std::vector<std::string>*>(records)->emplace_back(record);
    }

    // The library's broken contracts end the process the way the engine's own do: the program's record, then
    // std::terminate (which the library calls when this returns).
    void ReportLibraryFailure(const char* const report) noexcept
    {
        ReportContractFailure(report);
    }

    // An effect of the engine with the library's kind and the one parameter the library's effect has.
    struct EffectEntry
    {
        AudioEffectType type;
        PhantomAudio::EffectKind kind;
        AudioEffectParameter parameter;
        PhantomAudio::EffectParameter libraryParameter;
        // What the parameter is until the Client sets it: the same as behind the FMOD backend. The library's own first
        // values leave the sound as it is.
        float first;
    };
    constexpr std::array<EffectEntry, 3> Effects{{
        {AudioEffectType::LowPass, PhantomAudio::EffectKind::LowPass, AudioEffectParameter::CutoffHz,
         PhantomAudio::EffectParameter::CutoffHz, 5000.0F},
        {AudioEffectType::HighPass, PhantomAudio::EffectKind::HighPass, AudioEffectParameter::CutoffHz,
         PhantomAudio::EffectParameter::CutoffHz, 5000.0F},
        {AudioEffectType::Reverb, PhantomAudio::EffectKind::Reverb, AudioEffectParameter::WetLevelDb,
         PhantomAudio::EffectParameter::WetDecibels, -6.0F},
    }};

    // An effect of the library, taken off its bus when destroyed. It ends with the bus: afterwards every call gives the
    // library's reason.
    class PhantomAudioEffect final : public IAudioEffectBackend
    {
    public:
        PhantomAudioEffect(std::weak_ptr<PhantomAudio::System> library, const EffectEntry& entry,
                           const PhantomAudio::EffectId id) noexcept
            : library_(std::move(library)), entry_(entry), id_(id)
        {
        }
        ~PhantomAudioEffect() override
        {
            if (const std::shared_ptr<PhantomAudio::System> library = library_.lock())
                library->RemoveEffect(id_);
        }
        PhantomAudioEffect(const PhantomAudioEffect&) = delete;
        PhantomAudioEffect& operator=(const PhantomAudioEffect&) = delete;

        [[nodiscard]] AudioEffectType Type() const noexcept override { return entry_.type; }
        [[nodiscard]] std::optional<std::string> SetBypass(const bool bypass) override
        {
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            return library != nullptr ? ReasonOf(library->SetEffectBypassed(id_, bypass)) : std::string(PhantomAudioGoneMessage);
        }
        [[nodiscard]] std::optional<std::string> SetParameter(const AudioEffectParameter parameter, const float value) override
        {
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            if (library == nullptr)
                return std::string(PhantomAudioGoneMessage);
            if (parameter != entry_.parameter)
                return "The requested parameter is not supported by this effect.";
            return ReasonOf(library->SetEffectParameter(id_, entry_.libraryParameter, value));
        }

    private:
        // Observed, not owned, like the bus's.
        std::weak_ptr<PhantomAudio::System> library_;
        EffectEntry entry_;
        PhantomAudio::EffectId id_;
    };

    // A bus of the library. Destroying it leaves its voices and child buses playing under the master bus.
    class PhantomAudioBus final : public IAudioBusBackend
    {
    public:
        PhantomAudioBus(std::weak_ptr<PhantomAudio::System> library, std::string name, const PhantomAudio::BusId id)
            : library_(std::move(library)), name_(std::move(name)), id_(id)
        {
        }
        ~PhantomAudioBus() override
        {
            if (const std::shared_ptr<PhantomAudio::System> library = library_.lock())
                library->DestroyBus(id_);
        }
        PhantomAudioBus(const PhantomAudioBus&) = delete;
        PhantomAudioBus& operator=(const PhantomAudioBus&) = delete;

        [[nodiscard]] PhantomAudio::BusId Id() const noexcept { return id_; }

        [[nodiscard]] std::string_view Name() const noexcept override { return name_; }
        [[nodiscard]] std::optional<std::string> SetVolume(const float volume) override
        {
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            return library != nullptr ? ReasonOf(library->SetBusVolume(id_, volume)) : std::string(PhantomAudioGoneMessage);
        }
        [[nodiscard]] std::optional<std::string> SetPitch(const float pitch) override
        {
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            return library != nullptr ? ReasonOf(library->SetBusPitch(id_, pitch)) : std::string(PhantomAudioGoneMessage);
        }
        [[nodiscard]] std::optional<std::string> SetMuted(const bool muted) override
        {
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            return library != nullptr ? ReasonOf(library->SetBusMuted(id_, muted)) : std::string(PhantomAudioGoneMessage);
        }
        [[nodiscard]] std::optional<std::string> AddFadePoint(const std::uint64_t dspClock, const float volume,
                                                              const bool ramp) override
        {
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            return library != nullptr ? ReasonOf(library->AddBusFadePoint(id_, dspClock, volume, ramp))
                                      : std::string(PhantomAudioGoneMessage);
        }
        [[nodiscard]] std::optional<std::string> ClearFadePoints(const std::uint64_t beginDspClock,
                                                                 const std::uint64_t endDspClock) override
        {
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            return library != nullptr ? ReasonOf(library->ClearBusFadePoints(id_, beginDspClock, endDspClock))
                                      : std::string(PhantomAudioGoneMessage);
        }
        [[nodiscard]] std::variant<std::unique_ptr<IAudioEffectBackend>, std::string> AddEffect(
            const AudioEffectType type) override
        {
            const std::shared_ptr<PhantomAudio::System> library = library_.lock();
            if (library == nullptr)
                return std::string(PhantomAudioGoneMessage);
            const auto entry = std::ranges::find(Effects, type, &EffectEntry::type);
            if (entry == Effects.end())
                return "The PhantomAudio backend has low-pass, high-pass and reverb effects only.";
            const PhantomAudio::Made<PhantomAudio::EffectId> made = library->AddEffect(id_, entry->kind);
            if (made.failure != nullptr)
                return std::string(made.failure);
            auto effect = std::make_unique<PhantomAudioEffect>(library_, *entry, made.id);
            if (std::optional<std::string> failed = effect->SetParameter(entry->parameter, entry->first))
                return std::move(*failed);
            return effect;
        }

    private:
        // Observed, not owned: the backend owns the library and can shut down before the Client lets go of the bus.
        std::weak_ptr<PhantomAudio::System> library_;
        std::string name_;
        PhantomAudio::BusId id_;
    };
} // namespace

std::optional<std::string> ReasonOf(const PhantomAudio::Result& result)
{
    return result.failure != nullptr ? std::optional<std::string>(result.failure) : std::nullopt;
}

std::weak_ptr<PhantomAudio::System> LibraryOf(const std::shared_ptr<PhantomAudioCore>& core) noexcept
{
    return core != nullptr ? std::shared_ptr<PhantomAudio::System>(core, &core->library) : nullptr;
}

PhantomAudio::BusId PhantomAudioBusIdOf(const IAudioBusBackend* const bus) noexcept
{
    return bus != nullptr ? static_cast<const PhantomAudioBus*>(bus)->Id() : PhantomAudio::BusId{};
}

PhantomAudioBackend::PhantomAudioBackend()
{
    PhantomAudio::SetFailureHandler(&ReportLibraryFailure);
}

PhantomAudioBackend::~PhantomAudioBackend()
{
    Shutdown();
}

std::optional<std::string> PhantomAudioBackend::Initialize(const AudioConfig& config)
{
    Shutdown();
    if (config.dspBufferCount <= 0)
        return BufferCountMessage;
    if (!std::isfinite(config.streamBlockSeconds) || config.streamBlockSeconds <= 0.0)
        return "The length of a stream block must be positive.";

    PhantomAudio::Config library;
    library.output = KindOf(config.preferredBackend);
    library.device = config.driverIndex.value_or(PhantomAudio::NoDevice);
    library.sampleRate = config.sampleRate.value_or(PhantomAudio::DeviceRate);
    library.blockFrames = config.dspBufferLength;
    library.limits.voices = static_cast<std::uint32_t>(std::max(config.maxVirtualChannels, 1));
    library.observer = &OnBlock;
    library.observerContext = this;
    observer_ = config.mixObserver;
    bufferCount_ = config.dspBufferCount;

    std::shared_ptr<PhantomAudioCore> started = std::make_shared<PhantomAudioCore>();
    started->streamBlockSeconds = config.streamBlockSeconds;
    started->streamReaderOpener = config.streamReaderOpener;
    if (std::optional<std::string> failed = ReasonOf(started->library.Start(library)))
    {
        observer_ = nullptr;
        return failed;
    }
    core_ = std::move(started);
    // The blocks mixed since the stream started were recorded before the estimator knew the rate: it starts anew.
    clockEpoch_ = core_->library.ClockEpoch();
    ResetClockEstimate();
    ReadDevices();
    core_->library.TakeRecords(&AddRecord, &records_);
    return std::nullopt;
}

void PhantomAudioBackend::Update()
{
    if (core_ == nullptr)
        return;
    core_->library.Update();
    Follow();
}

void PhantomAudioBackend::Shutdown() noexcept
{
    // The output's thread is stopped while the library can still be asked (an observer may read the clock from its
    // block); nothing calls OnBlock afterwards. Then the library goes.
    if (core_ != nullptr)
        core_->library.Shutdown();
    core_.reset();
    observer_ = nullptr;
    devices_.clear();
}

std::vector<std::string> PhantomAudioBackend::TakeRecords()
{
    if (core_ != nullptr)
    {
        // What the library has to say of a sound released since the last update comes along.
        core_->library.TakeRecords(&AddRecord, &records_);
        std::ranges::move(std::exchange(core_->records, {}), std::back_inserter(records_));
    }
    return std::exchange(records_, {});
}

void PhantomAudioBackend::FinishReleases()
{
    if (core_ != nullptr)
        core_->release.WaitUntilIdle();
}

std::string_view PhantomAudioBackend::Name() const noexcept
{
    return "PhantomAudio";
}

AudioOutputBackend PhantomAudioBackend::RequestedOutput() const noexcept
{
    return core_ != nullptr ? BackendOf(core_->library.RequestedOutput()) : AudioOutputBackend::Automatic;
}

AudioOutputBackend PhantomAudioBackend::ActiveOutput() const noexcept
{
    return core_ != nullptr ? BackendOf(core_->library.Stream().kind) : AudioOutputBackend::NoSound;
}

std::optional<std::string> PhantomAudioBackend::SetOutputBackend(const AudioOutputBackend backend)
{
    if (core_ == nullptr)
        return std::string(PhantomAudioGoneMessage);
    std::optional<std::string> failed = ReasonOf(core_->library.SetOutput(KindOf(backend)));
    Follow();
    return failed;
}

int PhantomAudioBackend::DriverCount() const noexcept
{
    return static_cast<int>(devices_.size());
}

const std::vector<AudioDeviceInfo>& PhantomAudioBackend::OutputDrivers() const noexcept
{
    return devices_;
}

std::optional<int> PhantomAudioBackend::ActiveDriverIndex() const noexcept
{
    const int device = core_ != nullptr ? core_->library.Stream().device : PhantomAudio::NoDevice;
    return device != PhantomAudio::NoDevice ? std::optional<int>(device) : std::nullopt;
}

std::optional<std::string> PhantomAudioBackend::SetOutputDriver(const int driverIndex)
{
    if (core_ == nullptr)
        return std::string(PhantomAudioGoneMessage);
    std::optional<std::string> failed = ReasonOf(core_->library.SetDevice(driverIndex));
    Follow();
    return failed;
}

bool PhantomAudioBackend::ExclusiveOutputHeld() const noexcept
{
    return core_ == nullptr || core_->library.ExclusiveHeld();
}

std::optional<std::string> PhantomAudioBackend::SetExclusiveOutputHeld(const bool held)
{
    if (core_ == nullptr)
        return std::string(PhantomAudioGoneMessage);
    std::optional<std::string> failed = ReasonOf(core_->library.SetExclusiveHeld(held));
    Follow();
    return failed;
}

std::optional<std::string> PhantomAudioBackend::UseDefaultOutputDriver()
{
    if (core_ == nullptr)
        return std::string(PhantomAudioGoneMessage);
    std::optional<std::string> failed = ReasonOf(core_->library.SetDevice(PhantomAudio::NoDevice));
    Follow();
    return failed;
}

std::optional<int> PhantomAudioBackend::RequestedSampleRate() const noexcept
{
    const int rate = core_ != nullptr ? core_->library.RequestedSampleRate() : PhantomAudio::DeviceRate;
    return rate != PhantomAudio::DeviceRate ? std::optional<int>(rate) : std::nullopt;
}

int PhantomAudioBackend::SampleRate() const noexcept
{
    return core_ != nullptr ? core_->library.Stream().sampleRate : 0;
}

std::uint32_t PhantomAudioBackend::DspBufferLength() const noexcept
{
    return core_ != nullptr ? core_->library.Stream().blockFrames : 0;
}

int PhantomAudioBackend::DspBufferCount() const noexcept
{
    return bufferCount_;
}

double PhantomAudioBackend::EstimatedDspLatencyMilliseconds() const noexcept
{
    const PhantomAudio::StreamInfo stream = core_ != nullptr ? core_->library.Stream() : PhantomAudio::StreamInfo{};
    if (stream.sampleRate <= 0)
        return 0.0;
    return static_cast<double>(stream.bufferFrames) * MillisecondsPerSecond / static_cast<double>(stream.sampleRate);
}

std::optional<std::string> PhantomAudioBackend::SetSampleRate(const int sampleRate)
{
    if (core_ == nullptr)
        return std::string(PhantomAudioGoneMessage);
    std::optional<std::string> failed = ReasonOf(core_->library.SetSampleRate(sampleRate));
    Follow();
    return failed;
}

std::optional<std::string> PhantomAudioBackend::SetDspBufferSize(const std::uint32_t bufferLength, const int bufferCount)
{
    if (core_ == nullptr)
        return std::string(PhantomAudioGoneMessage);
    if (bufferCount <= 0)
        return BufferCountMessage;
    std::optional<std::string> failed = ReasonOf(core_->library.SetBlockFrames(bufferLength));
    Follow();
    if (!failed)
        bufferCount_ = bufferCount;
    return failed;
}

AudioBufferLengths PhantomAudioBackend::DspBufferLengths() const noexcept
{
    if (core_ == nullptr)
        return {};
    const PhantomAudio::StreamInfo stream = core_->library.Stream();
    return AudioBufferLengths{stream.deviceBlockFrames, stream.leastBlockFrames, stream.mostBlockFrames, stream.blockStepFrames};
}

std::uint64_t PhantomAudioBackend::DspClock() const noexcept
{
    return core_ != nullptr ? core_->library.Clock() : 0;
}

AudioMixerClockEstimate PhantomAudioBackend::EstimateDspClock(const std::int64_t performanceCounterTicks) noexcept
{
    return clock_.Estimate(performanceCounterTicks, DspClock());
}

std::uint32_t PhantomAudioBackend::OutputLatencyFrames() const noexcept
{
    return core_ != nullptr ? core_->library.OutputLatencyFrames() : 0;
}

bool PhantomAudioBackend::ClockCorrection() const noexcept
{
    return core_ != nullptr && core_->library.CorrectsDrift();
}

std::optional<std::string> PhantomAudioBackend::SetClockCorrection(const bool corrects)
{
    if (core_ == nullptr)
        return std::string(PhantomAudioGoneMessage);
    core_->library.SetCorrectsDrift(corrects);
    return std::nullopt;
}

std::variant<std::unique_ptr<IAudioBusBackend>, std::string> PhantomAudioBackend::CreateBus(
    const std::string_view name, IAudioBusBackend* const parent)
{
    if (core_ == nullptr)
        return std::string(PhantomAudioGoneMessage);
    const PhantomAudio::Made<PhantomAudio::BusId> made = core_->library.CreateBus(PhantomAudioBusIdOf(parent));
    if (made.failure != nullptr)
        return std::string(made.failure);
    return std::make_unique<PhantomAudioBus>(LibraryOf(core_), std::string(name), made.id);
}

void PhantomAudioBackend::OnBlock(void* const context, const PhantomAudio::BlockInfo& block) noexcept
{
    PhantomAudioBackend& backend = *static_cast<PhantomAudioBackend*>(context);
    // A block in which the clock stood still tells nothing of how the clock runs.
    if (block.clockMoved)
        backend.clock_.RecordMixedBlock(block.performanceCounterTicks, block.clock);
    if (backend.observer_ != nullptr)
        backend.observer_->OnMixed(
            std::span<const float>(block.samples, static_cast<std::size_t>(block.frames) * block.channels), block.channels);
}

void PhantomAudioBackend::Follow()
{
    PhantomAudio::System& library = core_->library;
    // The clock began anew (a stream started, or the clock stood still to wait): the estimator's history knows
    // nothing of it and would run ahead or behind for as long as it remembers the blocks before.
    if (const std::uint64_t epoch = library.ClockEpoch(); epoch != clockEpoch_)
    {
        clockEpoch_ = epoch;
        ResetClockEstimate();
    }
    ReadDevices();
    library.TakeRecords(&AddRecord, &records_);
}

void PhantomAudioBackend::ResetClockEstimate() noexcept
{
    const PhantomAudio::StreamInfo stream = core_->library.Stream();
    const bool device = stream.kind == PhantomAudio::OutputKind::Wasapi;
    clock_.Reset(stream.sampleRate, TicksPerSecond(), device ? AudioMixerWakes::PlayedFrames : AudioMixerWakes::WholeBlocks);
}

void PhantomAudioBackend::ReadDevices()
{
    const PhantomAudio::System& library = core_->library;
    const int count = library.DeviceCount();
    bool same = static_cast<std::size_t>(count) == devices_.size();
    for (int index = 0; same && index < count; ++index)
        same = Same(devices_[static_cast<std::size_t>(index)], library.Device(index));
    if (same)
        return;
    devices_.clear();
    for (int index = 0; index < count; ++index)
    {
        const PhantomAudio::DeviceInfo read = library.Device(index);
        devices_.push_back(AudioDeviceInfo{BackendOf(read.kind), read.index, read.name, read.sampleRate, read.channels});
    }
}
} // namespace PhantomCore

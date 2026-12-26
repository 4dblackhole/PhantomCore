#include "FmodAudioBackend.h"
#include "Backend/Fmod/FmodError.h"

#include "FmodAudioBus.h"

#include <fmod_errors.h>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>


namespace PhantomCore
{
namespace
{
    // The output APIs the engine names: FMOD's output type and the name logs and errors use. The first is also what
    // anything else maps to (FMOD's autodetect).
    struct OutputEntry
    {
        AudioOutputBackend backend;
        FMOD_OUTPUTTYPE fmod;
        std::string_view name;
    };
    constexpr std::array<OutputEntry, 5> Outputs{{
        {AudioOutputBackend::Automatic, FMOD_OUTPUTTYPE_AUTODETECT, "Automatic"},
        {AudioOutputBackend::Wasapi, FMOD_OUTPUTTYPE_WASAPI, "WASAPI"},
        {AudioOutputBackend::Asio, FMOD_OUTPUTTYPE_ASIO, "ASIO"},
        {AudioOutputBackend::NoSound, FMOD_OUTPUTTYPE_NOSOUND, "NoSound"},
        {AudioOutputBackend::Offline, FMOD_OUTPUTTYPE_NOSOUND_NRT, "Offline"},
    }};

    // FMOD's WASAPI output is the shared one.
    constexpr std::string_view NoExclusiveOutputMessage = "FMOD has no WASAPI exclusive output.";

    // The Offline mixer's rate when none is asked for: it has no device whose rate it could take.
    constexpr int OfflineSampleRate = 48000;

    // Whether the output plays on a device that a driver list describes.
    [[nodiscard]] bool HasDevices(const AudioOutputBackend backend) noexcept
    {
        return backend != AudioOutputBackend::NoSound && backend != AudioOutputBackend::Offline;
    }

    const OutputEntry& OutputOf(const AudioOutputBackend backend) noexcept
    {
        const auto found = std::ranges::find(Outputs, backend, &OutputEntry::backend);
        return found != Outputs.end() ? *found : Outputs.front();
    }

    FMOD_OUTPUTTYPE ToFmodOutput(const AudioOutputBackend backend) noexcept
    {
        return OutputOf(backend).fmod;
    }

    AudioOutputBackend FromFmodOutput(const FMOD_OUTPUTTYPE output) noexcept
    {
        const auto found = std::ranges::find(Outputs, output, &OutputEntry::fmod);
        return found != Outputs.end() ? found->backend : Outputs.front().backend;
    }

    std::string OutputBackendName(const AudioOutputBackend backend)
    {
        return std::string(OutputOf(backend).name);
    }

    bool OutputMatchesRequest(
        const AudioOutputBackend requested,
        const AudioOutputBackend active) noexcept
    {
        // Autodetect intentionally resolves to a concrete output API.
        return requested == AudioOutputBackend::Automatic ||
            requested == active;
    }

    std::string MakeOutputMismatchError(
        const AudioOutputBackend requested,
        const AudioOutputBackend active)
    {
        return std::string("FMOD requested ") +
            OutputBackendName(requested) + " but activated " +
            OutputBackendName(active) + ".";
    }

    void DebugLog(const std::string& message)
    {
        OutputDebugStringA(("[PhantomCore.Audio] " + message + "\n").c_str());
    }

    // FMOD calls this from System::update on the thread that updates the system. The system user data is the
    // backend flag that Update reads right after System::update returns.
    FMOD_RESULT F_CALL MarkDeviceListChanged(
        FMOD_SYSTEM* const,
        const FMOD_SYSTEM_CALLBACK_TYPE type,
        void* const,
        void* const,
        void* const userData)
    {
        if ((type & FMOD_SYSTEM_CALLBACK_DEVICELISTCHANGED) != 0 && userData != nullptr)
            *static_cast<bool*>(userData) = true;
        return FMOD_OK;
    }

    // Mixer-thread callback of the pass-through probe on the master group.
    // It only copies the block and records when the block was mixed; it
    // calls no FMOD API beyond the DSP state functions meant for callbacks.
    FMOD_RESULT F_CALL RecordMixerClock(
        FMOD_DSP_STATE* const state,
        float* const inBuffer,
        float* const outBuffer,
        const unsigned int length,
        const int inChannels,
        int* const outChannels)
    {
        std::copy_n(
            inBuffer,
            static_cast<std::size_t>(length) * static_cast<std::size_t>(inChannels),
            outBuffer);
        *outChannels = inChannels;

        LARGE_INTEGER counter{};
        QueryPerformanceCounter(&counter);
        void* userData = nullptr;
        unsigned long long blockClock = 0;
        unsigned int blockOffset = 0;
        unsigned int blockLength = 0;
        if (state->functions->getuserdata(state, &userData) != FMOD_OK ||
            state->functions->getclock(state, &blockClock, &blockOffset, &blockLength) != FMOD_OK)
        {
            return FMOD_OK;
        }
        if (userData != nullptr)
        {
            static_cast<FmodAudioBackend*>(userData)->OnBlockMixed(
                counter.QuadPart, static_cast<std::uint64_t>(blockClock) + length,
                std::span<const float>(inBuffer, static_cast<std::size_t>(length) * static_cast<std::size_t>(inChannels)),
                static_cast<std::uint32_t>(inChannels));
        }
        return FMOD_OK;
    }

    constexpr int LowestSampleRate = 8000, HighestSampleRate = 192000;
    bool IsSupportedSampleRate(const int rate) noexcept
    {
        return rate >= LowestSampleRate && rate <= HighestSampleRate;
    }

    std::int64_t PerformanceCounterFrequency() noexcept
    {
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        return frequency.QuadPart;
    }
}

FmodAudioBackend::~FmodAudioBackend()
{
    Shutdown();
}

std::optional<std::string> FmodAudioBackend::Initialize(
    const AudioConfig& config)
{
    Shutdown();
    if (config.sampleRate && !IsSupportedSampleRate(*config.sampleRate))
    {
        return "The FMOD mixer sample rate must be between 8000 and 192000 Hz.";
    }
    if (config.dspBufferLength == 0 || config.dspBufferCount <= 0)
    {
        return "The FMOD DSP buffer length and count must be positive.";
    }
    if (config.preferredBackend == AudioOutputBackend::WasapiExclusive)
    {
        return std::string(NoExclusiveOutputMessage);
    }

    if (!std::isfinite(config.streamBlockSeconds) || config.streamBlockSeconds <= 0)
    {
        return "The length of a stream block must be positive.";
    }

    requestedOutput_ = config.preferredBackend;
    requestedSampleRate_ = config.sampleRate;
    dspBufferLength_ = config.dspBufferLength;
    dspBufferCount_ = config.dspBufferCount;
    maxVirtualChannels_ = config.maxVirtualChannels;
    nativeWindowHandle_ = config.nativeWindowHandle;
    mixObserver_ = config.mixObserver;

    if (std::optional<std::string> failure = OpenConfiguredSystem(config))
    {
        Shutdown();
        return failure;
    }
    return std::nullopt;
}

std::optional<std::string> FmodAudioBackend::OpenConfiguredSystem(const AudioConfig& config)
{
    // Every step that fails says why.
    if (auto failed = CreateSystem())
        return failed;
    if (auto failed = InitializeMixer(requestedOutput_, requestedSampleRate_, dspBufferLength_, dspBufferCount_,
                                      std::nullopt))
        return failed;

    lifetime_->streamBlockSeconds = config.streamBlockSeconds;
    lifetime_->streamReaderOpener = config.streamReaderOpener;

    // The first driver query occurs only after System::init succeeds and
    // is scoped to the one output API that FMOD actually selected.
    if (auto failed = EnumerateCurrentDrivers())
        return failed;
    if (config.driverIndex.has_value())
        return SetOutputDriver(*config.driverIndex);
    return std::nullopt;
}

void FmodAudioBackend::Update()
{
    if (!initialized_ || system_ == nullptr)
    {
        return;
    }
    const FMOD_RESULT result = system_->update();
    if (result != FMOD_OK)
    {
        DebugLog(FmodDetail::MakeFmodError("FMOD::System::update", result));
    }
    if (std::exchange(deviceListChanged_, false))
        FollowDeviceListChange();
}

// An output device was plugged in, removed or changed. The driver list is read again; the device in use keeps
// playing when it is still there (its index may have moved), and the system default takes over when it is gone.
void FmodAudioBackend::FollowDeviceListChange()
{
    const bool hadDevice = activeDriverIndex_.has_value() && *activeDriverIndex_ < static_cast<int>(currentDrivers_.size());
    const std::string previous = hadDevice ? currentDrivers_[static_cast<std::size_t>(*activeDriverIndex_)].name
                                           : std::string{};
    if (const auto failed = EnumerateCurrentDrivers())
    {
        records_.push_back("output device list changed; the devices could not be read: " + *failed);
        return;
    }
    RefreshRuntimeState();
    const auto kept = std::ranges::find(currentDrivers_, previous, &AudioDeviceInfo::name);
    if (!hadDevice || kept != currentDrivers_.end())
    {
        records_.push_back("output device list changed, " + std::to_string(currentDrivers_.size()) +
                           " devices; still playing on " + (hadDevice ? previous : std::string("the default")));
        return;
    }
    if (currentDrivers_.empty())
    {
        records_.push_back("output device list changed; no output device is left (" + previous + " was removed)");
        return;
    }
    const FMOD_RESULT result = system_->setDriver(0);
    RefreshRuntimeState();
    records_.push_back(result == FMOD_OK
        ? "output device " + previous + " was removed; playing on " + currentDrivers_.front().name
        : "output device " + previous + " was removed; " +
              FmodDetail::MakeFmodError("FMOD::System::setDriver", result));
}

std::vector<std::string> FmodAudioBackend::TakeRecords()
{
    auto records = std::exchange(records_, {});
    if (lifetime_ != nullptr)
        std::ranges::move(std::exchange(lifetime_->records, {}), std::back_inserter(records));
    return records;
}

void FmodAudioBackend::FinishReleases()
{
    if (lifetime_ != nullptr)
        lifetime_->release.WaitUntilIdle();
}

void FmodAudioBackend::Shutdown() noexcept
{
    DetachNativeObjects();
    if (system_ != nullptr)
    {
        if (initialized_)
        {
            static_cast<void>(system_->close());
        }
        system_.reset();
    }

    lifetime_.reset();
    deviceListChanged_ = false;
    records_.clear();
    requestedOutput_ = AudioOutputBackend::Automatic;
    activeOutput_ = AudioOutputBackend::NoSound;
    driverCount_ = 0;
    activeDriverIndex_.reset();
    currentDrivers_.clear();
    requestedSampleRate_.reset();
    sampleRate_ = 0;
    dspBufferLength_ = 0;
    dspBufferCount_ = 0;
    maxVirtualChannels_ = 256;
    nativeWindowHandle_ = nullptr;
    mixObserver_ = nullptr;
    initialized_ = false;
}

std::string_view FmodAudioBackend::Name() const noexcept
{
    return "FMOD Core";
}

AudioOutputBackend FmodAudioBackend::RequestedOutput() const noexcept
{
    return requestedOutput_;
}

AudioOutputBackend FmodAudioBackend::ActiveOutput() const noexcept
{
    return activeOutput_;
}

std::optional<std::string> FmodAudioBackend::SetOutputBackend(
    const AudioOutputBackend backend)
{
    if (!initialized_ || system_ == nullptr)
    {
        return "FMOD is not initialized.";
    }
    if (backend == requestedOutput_)
    {
        return std::nullopt;
    }
    if (backend == AudioOutputBackend::WasapiExclusive)
    {
        return std::string(NoExclusiveOutputMessage);
    }

    const AudioOutputBackend previousRequestedOutput = requestedOutput_;
    const FMOD_RESULT result = system_->setOutput(ToFmodOutput(backend));
    if (result != FMOD_OK)
    {
        return FmodDetail::MakeFmodError("FMOD::System::setOutput", result);
    }

    RefreshRuntimeState();
    if (!OutputMatchesRequest(backend, activeOutput_))
    {
        return RestoreOutputAfterFailedSwitch(previousRequestedOutput, MakeOutputMismatchError(backend, activeOutput_));
    }

    requestedOutput_ = backend;
    if (auto failed = EnumerateCurrentDrivers())
        return failed;
    return std::nullopt;
}

int FmodAudioBackend::DriverCount() const noexcept
{
    return driverCount_;
}

const std::vector<AudioDeviceInfo>&
FmodAudioBackend::OutputDrivers() const noexcept
{
    return currentDrivers_;
}

std::optional<int> FmodAudioBackend::ActiveDriverIndex() const noexcept
{
    return activeDriverIndex_;
}

std::optional<std::string> FmodAudioBackend::SetOutputDriver(
    const int driverIndex)
{
    if (!initialized_ || system_ == nullptr)
    {
        return "FMOD is not initialized.";
    }
    if (driverIndex < 0 || driverIndex >= driverCount_)
    {
        return "The selected FMOD output driver index is invalid.";
    }
    if (driverIndex == activeDriverIndex_)
    {
        return std::nullopt;
    }

    const FMOD_RESULT result = system_->setDriver(driverIndex);
    if (result != FMOD_OK)
    {
        return FmodDetail::MakeFmodError("FMOD::System::setDriver", result);
    }
    RefreshRuntimeState();
    return std::nullopt;
}

std::optional<std::string> FmodAudioBackend::UseDefaultOutputDriver()
{
    // FMOD lists the system's default device first. It is the default of this moment: a later change of the system's
    // default is not followed.
    return SetOutputDriver(0);
}

std::optional<int> FmodAudioBackend::RequestedSampleRate() const noexcept
{
    return requestedSampleRate_;
}

int FmodAudioBackend::SampleRate() const noexcept
{
    return sampleRate_;
}

std::uint32_t FmodAudioBackend::DspBufferLength() const noexcept
{
    return dspBufferLength_;
}

int FmodAudioBackend::DspBufferCount() const noexcept
{
    return dspBufferCount_;
}

double FmodAudioBackend::EstimatedDspLatencyMilliseconds() const noexcept
{
    if (sampleRate_ <= 0 || dspBufferLength_ == 0 || dspBufferCount_ <= 0)
    {
        return 0.0;
    }
    const double audibleBufferCount = std::max(
        0.5,
        static_cast<double>(dspBufferCount_) - 1.5);
    return static_cast<double>(dspBufferLength_) *
        audibleBufferCount * 1000.0 /
        static_cast<double>(sampleRate_);
}

std::optional<std::string> FmodAudioBackend::SetSampleRate(
    const int sampleRate)
{
    if (!IsSupportedSampleRate(sampleRate))
    {
        return "The FMOD mixer sample rate must be between 8000 and 192000 Hz.";
    }
    if (sampleRate == requestedSampleRate_)
    {
        return std::nullopt;
    }
    return RestartMixer(
        sampleRate,
        dspBufferLength_,
        dspBufferCount_);
}

std::optional<std::string> FmodAudioBackend::SetDspBufferSize(
    const std::uint32_t bufferLength,
    const int bufferCount)
{
    if (bufferLength == 0 || bufferCount <= 0)
    {
        return "The FMOD DSP buffer length and count must be positive.";
    }
    if (bufferLength == dspBufferLength_ &&
        bufferCount == dspBufferCount_)
    {
        return std::nullopt;
    }
    return RestartMixer(
        requestedSampleRate_,
        bufferLength,
        bufferCount);
}

std::uint64_t FmodAudioBackend::DspClock() const noexcept
{
    if (masterChannelGroup_ == nullptr)
    {
        return 0;
    }

    unsigned long long dspClock = 0;
    unsigned long long parentClock = 0;
    if (masterChannelGroup_->getDSPClock(
            &dspClock,
            &parentClock) != FMOD_OK)
    {
        return 0;
    }
    return static_cast<std::uint64_t>(dspClock);
}

AudioMixerClockEstimate FmodAudioBackend::EstimateDspClock(
    const std::int64_t performanceCounterTicks) noexcept
{
    return mixerClock_.Estimate(performanceCounterTicks, DspClock());
}

std::variant<std::unique_ptr<IAudioBusBackend>, std::string> FmodAudioBackend::CreateBus(
    const std::string_view name,
    IAudioBusBackend* const parent)
{
    if (!initialized_ || system_ == nullptr || masterChannelGroup_ == nullptr)
    {
        return "FMOD is not initialized.";
    }
    if (name.empty())
    {
        return "An audio bus name cannot be empty.";
    }

    FMOD::ChannelGroup* parentGroup = masterChannelGroup_;
    if (parent != nullptr)
    {
        auto* const fmodParent = dynamic_cast<FmodAudioBus*>(parent);
        if (fmodParent == nullptr || !fmodParent->HasLiveSystem())
        {
            return "The parent audio bus belongs to another backend or is invalid.";
        }
        parentGroup = fmodParent->NativeGroup();
    }

    const std::string ownedName(name);
    FMOD::ChannelGroup* created = nullptr;
    FMOD_RESULT result = system_->createChannelGroup(
        ownedName.c_str(),
        &created);
    if (result != FMOD_OK || created == nullptr)
    {
        return FmodDetail::MakeFmodError(
            "FMOD::System::createChannelGroup",
            result);
    }
    // Released here if adding it or making the bus fails.
    FmodHandle<FMOD::ChannelGroup> group(created, FmodSystemGeneration(lifetime_));

    result = parentGroup->addGroup(group.Get());
    if (result != FMOD_OK)
    {
        return FmodDetail::MakeFmodError(
            "FMOD::ChannelGroup::addGroup",
            result);
    }

    return std::make_unique<FmodAudioBus>(
        std::move(group),
        ownedName);
}

FMOD::System* FmodAudioBackend::NativeSystem() const noexcept
{
    return initialized_ ? system_.get() : nullptr;
}

const std::shared_ptr<FmodSystemLifetime>&
FmodAudioBackend::Lifetime() const noexcept
{
    return lifetime_;
}

bool FmodAudioBackend::IsMixerInitialized() const noexcept
{
    return initialized_ && system_ != nullptr;
}

std::optional<std::string> FmodAudioBackend::CreateSystem()
{
    FMOD::System* created = nullptr;
    FMOD_RESULT result = FMOD::System_Create(&created);
    if (result != FMOD_OK || created == nullptr)
    {
        return FmodDetail::MakeFmodError("FMOD::System_Create", result);
    }
    system_.reset(created);

    unsigned int runtimeVersion = 0;
    result = system_->getVersion(&runtimeVersion);
    if (result != FMOD_OK || runtimeVersion < FMOD_VERSION)
    {
        return result != FMOD_OK
            ? FmodDetail::MakeFmodError("FMOD::System::getVersion", result)
            : "The FMOD runtime DLL is older than the FMOD headers.";
    }

    // Losing the device in use must not go unnoticed: Update follows the new list (FollowDeviceListChange).
    result = system_->setUserData(&deviceListChanged_);
    if (result == FMOD_OK)
        result = system_->setCallback(&MarkDeviceListChanged, FMOD_SYSTEM_CALLBACK_DEVICELISTCHANGED);
    if (result != FMOD_OK)
        DebugLog(FmodDetail::MakeFmodError("FMOD::System::setCallback", result));

    lifetime_ = std::make_shared<FmodSystemLifetime>();
    return std::nullopt;
}

std::optional<std::string> FmodAudioBackend::InitializeMixer(
    const AudioOutputBackend output,
    const std::optional<int> sampleRate,
    const std::uint32_t bufferLength,
    const int bufferCount,
    const std::optional<int> driverIndex)
{
    FMOD_RESULT result = system_->setOutput(ToFmodOutput(output));
    if (result != FMOD_OK)
    {
        return FmodDetail::MakeFmodError("FMOD::System::setOutput", result);
    }

    const bool offline = output == AudioOutputBackend::Offline;
    if (sampleRate || offline)
    {
        result = system_->setSoftwareFormat(
            sampleRate.value_or(OfflineSampleRate),
            offline ? FMOD_SPEAKERMODE_STEREO : FMOD_SPEAKERMODE_DEFAULT,
            0);
        if (result != FMOD_OK)
        {
            return FmodDetail::MakeFmodError(
                "FMOD::System::setSoftwareFormat",
                result);
        }
    }

    result = system_->setDSPBufferSize(bufferLength, bufferCount);
    if (result != FMOD_OK)
    {
        return FmodDetail::MakeFmodError(
            "FMOD::System::setDSPBufferSize",
            result);
    }

    if (driverIndex.has_value() && HasDevices(output))
    {
        result = system_->setDriver(*driverIndex);
        if (result != FMOD_OK)
        {
            return FmodDetail::MakeFmodError("FMOD::System::setDriver", result);
        }
    }

    // The HWND is optional for other Windows outputs and is retained so a
    // later live switch to ASIO has the application handle FMOD expects.
    result = system_->init(
        maxVirtualChannels_,
        // Offline mixes faster than FMOD's stream thread follows, so its streams are read by update too.
        offline ? FMOD_INIT_STREAM_FROM_UPDATE : FMOD_INIT_NORMAL,
        nativeWindowHandle_);
    if (result != FMOD_OK)
    {
        return FmodDetail::MakeFmodError("FMOD::System::init", result);
    }

    initialized_ = true;
    if (lifetime_ != nullptr)
    {
        lifetime_->system = system_.get();
    }
    RefreshRuntimeState();
    if (!OutputMatchesRequest(output, activeOutput_))
    {
        std::string mismatch = MakeOutputMismatchError(output, activeOutput_);

        // System::init succeeded but resolved an exact request to another
        // output. Close that mixer so callers can retry a fallback safely.
        const FMOD_RESULT closeResult = CloseMixer();
        if (closeResult != FMOD_OK)
        {
            mismatch += " " +
                FmodDetail::MakeFmodError("FMOD::System::close", closeResult);
        }
        return mismatch;
    }
    AttachMixerClockProbe();
    return std::nullopt;
}

std::string FmodAudioBackend::RestoreOutputAfterFailedSwitch(
    const AudioOutputBackend previousRequestedOutput,
    const std::string& switchError)
{
    // A failed exact switch can leave FMOD on NoSound. Restore the last
    // requested output so the running game keeps usable audio.
    const FMOD_RESULT restoreResult = system_->setOutput(
        ToFmodOutput(previousRequestedOutput));
    RefreshRuntimeState();
    requestedOutput_ = previousRequestedOutput;

    const std::optional<std::string> enumerationError = EnumerateCurrentDrivers();
    if (restoreResult != FMOD_OK)
    {
        return switchError + " Restore failed: " +
            FmodDetail::MakeFmodError("FMOD::System::setOutput", restoreResult);
    }
    if (enumerationError)
    {
        return switchError +
            " The previous output was restored, but driver enumeration failed: " +
            *enumerationError;
    }
    return switchError + " The previous output was restored.";
}

std::optional<std::string> FmodAudioBackend::RestartMixer(
    const std::optional<int> sampleRate,
    const std::uint32_t bufferLength,
    const int bufferCount)
{
    if (!initialized_ || system_ == nullptr)
    {
        return "FMOD is not initialized.";
    }

    const std::optional<int> previousSampleRate = requestedSampleRate_;
    const int previousActualSampleRate = sampleRate_;
    const std::uint32_t previousBufferLength = dspBufferLength_;
    const int previousBufferCount = dspBufferCount_;
    const std::optional<int> previousDriver = activeDriverIndex_;
    const AudioOutputBackend previousActiveOutput = activeOutput_;

    const FMOD_RESULT closeResult = CloseMixer();
    if (closeResult != FMOD_OK)
    {
        return FmodDetail::MakeFmodError("FMOD::System::close", closeResult);
    }

    const std::optional<std::string> requestedError =
        InitializeMixer(requestedOutput_, sampleRate, bufferLength, bufferCount, previousDriver);
    if (!requestedError)
    {
        requestedSampleRate_ = sampleRate;
        if (activeOutput_ != previousActiveOutput)
            return EnumerateCurrentDrivers();
        return std::nullopt;
    }

    // Restore the last working configuration when the new mixer values
    // are rejected. No clips can be alive while AudioSystem calls here.
    const std::optional<std::string> recoveryError =
        InitializeMixer(requestedOutput_, previousSampleRate.value_or(previousActualSampleRate), previousBufferLength,
                        previousBufferCount, previousDriver);
    if (!recoveryError)
    {
        requestedSampleRate_ = previousSampleRate;
        return *requestedError + " Previous mixer settings were restored.";
    }

    std::string failure = *requestedError + " | Recovery failed: " + *recoveryError;
    Shutdown();
    return failure;
}

std::optional<std::string> FmodAudioBackend::EnumerateCurrentDrivers()
{
    currentDrivers_.clear();
    driverCount_ = 0;
    if (!HasDevices(activeOutput_))
    {
        return std::nullopt;
    }

    FMOD_RESULT result = system_->getNumDrivers(&driverCount_);
    if (result != FMOD_OK)
    {
        driverCount_ = 0;
        return FmodDetail::MakeFmodError("FMOD::System::getNumDrivers", result);
    }

    currentDrivers_.reserve(static_cast<std::size_t>(driverCount_));
    for (int driverIndex = 0; driverIndex < driverCount_; ++driverIndex)
    {
        std::array<char, 512> name{};
        FMOD_GUID guid{};
        int systemRate = 0;
        FMOD_SPEAKERMODE speakerMode = FMOD_SPEAKERMODE_DEFAULT;
        int speakerChannels = 0;
        result = system_->getDriverInfo(
            driverIndex,
            name.data(),
            static_cast<int>(name.size()),
            &guid,
            &systemRate,
            &speakerMode,
            &speakerChannels);
        if (result != FMOD_OK)
        {
            DebugLog(
                FmodDetail::MakeFmodError("FMOD::System::getDriverInfo", result) +
                " for " + OutputBackendName(activeOutput_) +
                " driver " + std::to_string(driverIndex));
            continue;
        }

        currentDrivers_.push_back(AudioDeviceInfo{
            activeOutput_,
            driverIndex,
            name.data(),
            systemRate,
            speakerChannels});
    }

    DebugLog(
        std::string(OutputBackendName(activeOutput_)) +
        " enumeration found " +
        std::to_string(currentDrivers_.size()) + " of " +
        std::to_string(driverCount_) + " FMOD drivers.");
    return std::nullopt;
}

void FmodAudioBackend::RefreshRuntimeState() noexcept
{
    FMOD_OUTPUTTYPE output = FMOD_OUTPUTTYPE_UNKNOWN;
    activeOutput_ = system_->getOutput(&output) == FMOD_OK
        ? FromFmodOutput(output)
        : requestedOutput_;

    // FMOD reports a negative index when the output has no device in use.
    int driver = -1;
    const bool hasDriver = system_->getDriver(&driver) == FMOD_OK && driver >= 0;
    activeDriverIndex_ = hasDriver ? std::optional<int>(driver) : std::nullopt;

    FMOD_SPEAKERMODE speakerMode = FMOD_SPEAKERMODE_DEFAULT;
    int rawSpeakers = 0;
    if (system_->getSoftwareFormat(
            &sampleRate_,
            &speakerMode,
            &rawSpeakers) != FMOD_OK)
    {
        sampleRate_ = 0;
    }

    unsigned int bufferLength = 0;
    int bufferCount = 0;
    if (system_->getDSPBufferSize(
            &bufferLength,
            &bufferCount) == FMOD_OK)
    {
        dspBufferLength_ = bufferLength;
        dspBufferCount_ = bufferCount;
    }

    if (system_->getMasterChannelGroup(&masterChannelGroup_) != FMOD_OK)
    {
        masterChannelGroup_ = nullptr;
    }

    // An output, driver, or mixer change can change the rate or restart
    // the clock, so earlier mixer history no longer applies.
    ResetMixerClock();
}

void FmodAudioBackend::InvalidateNativeObjects() noexcept
{
    if (lifetime_ != nullptr)
    {
        lifetime_->system = nullptr;
        ++lifetime_->generation;
    }
}

void FmodAudioBackend::DetachNativeObjects() noexcept
{
    ReleaseMixerClockProbe();
    InvalidateNativeObjects();
    masterChannelGroup_ = nullptr;
}

FMOD_RESULT FmodAudioBackend::CloseMixer() noexcept
{
    DetachNativeObjects();
    const FMOD_RESULT result = system_->close();
    initialized_ = false;
    return result;
}

void FmodAudioBackend::ResetMixerClock() noexcept
{
    mixerClock_.Reset(sampleRate_, PerformanceCounterFrequency());
}

void FmodAudioBackend::OnBlockMixed(const std::int64_t performanceCounterTicks, const std::uint64_t dspClockAfterBlock,
                                    const std::span<const float> samples, const std::uint32_t channels) noexcept
{
    mixerClock_.RecordMixedBlock(performanceCounterTicks, dspClockAfterBlock);
    if (mixObserver_ != nullptr)
        mixObserver_->OnMixed(samples, channels);
}

void FmodAudioBackend::AttachMixerClockProbe() noexcept
{
    if (mixerClockProbe_.Get() != nullptr || masterChannelGroup_ == nullptr)
    {
        return;
    }

    // Without the probe, EstimateDspClock keeps returning the raw clock.
    FMOD_DSP_DESCRIPTION description{};
    description.pluginsdkversion = FMOD_PLUGIN_SDK_VERSION;
    constexpr char probeName[] = "PhantomCore mixer clock";
    std::copy_n(probeName, sizeof(probeName), description.name);
    description.numinputbuffers = 1;
    description.numoutputbuffers = 1;
    description.read = &RecordMixerClock;
    description.userdata = this;

    FMOD::DSP* probe = nullptr;
    FMOD_RESULT result = system_->createDSP(&description, &probe);
    if (result != FMOD_OK || probe == nullptr)
    {
        DebugLog(FmodDetail::MakeFmodError("FMOD::System::createDSP", result));
        return;
    }
    // A silent mix would reach the probe in one channel; what Offline gives out is always stereo.
    if (activeOutput_ == AudioOutputBackend::Offline)
        static_cast<void>(probe->setChannelFormat(FMOD_CHANNELMASK_STEREO, 2, FMOD_SPEAKERMODE_STEREO));
    result = masterChannelGroup_->addDSP(FMOD_CHANNELCONTROL_DSP_HEAD, probe);
    if (result != FMOD_OK)
    {
        DebugLog(FmodDetail::MakeFmodError("FMOD::ChannelGroup::addDSP", result));
        static_cast<void>(probe->release());
        return;
    }
    mixerClockProbe_ = FmodHandle<FMOD::DSP>(probe, FmodSystemGeneration(lifetime_));
}

void FmodAudioBackend::ReleaseMixerClockProbe() noexcept
{
    if (mixerClockProbe_.Get() == nullptr)
    {
        return;
    }
    if (masterChannelGroup_ != nullptr)
    {
        static_cast<void>(masterChannelGroup_->removeDSP(mixerClockProbe_.Get()));
    }
    // Called before InvalidateNativeObjects, so the probe's generation is still live and it is released.
    mixerClockProbe_.Reset();
}

} // namespace PhantomCore

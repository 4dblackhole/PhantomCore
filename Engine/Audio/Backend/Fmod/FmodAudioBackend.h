#pragma once

#include "Decode/BackgroundRelease.h"
#include "System/AudioSystem.h"
#include "System/Borrowed.h"

#include <fmod.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>


// Shared only with Client-owned FmodAudioClip objects so they can detect
// that their native FMOD objects were invalidated by system shutdown.
namespace PhantomCore
{
struct FmodSystemLifetime
{
    // The backend's system (FmodAudioBackend::system_ owns it); null once it is released.
    FMOD::System* system{};
    std::uint64_t generation{};
    double streamBlockSeconds{PcmBlockStream::BlockSeconds};
    // AudioConfig::streamReaderOpener; empty is OpenSeekablePcm.
    SeekablePcmOpener streamReaderOpener;
    // What released clips have to say; the Client thread that releases them and takes the records uses it.
    std::vector<std::string> records;
    // Large PCM of released clips is destroyed here.
    BackgroundRelease release;
};

// The FMOD system generation a native object was made in. System::close frees every object of its
// generation, so an owner uses or releases its object only while IsLive.
class FmodSystemGeneration final
{
public:
    FmodSystemGeneration() noexcept = default;
    explicit FmodSystemGeneration(std::shared_ptr<FmodSystemLifetime> lifetime) noexcept
        : lifetime_(std::move(lifetime)),
          generation_(lifetime_ != nullptr ? lifetime_->generation : 0)
    {
    }

    // Lends this object to Borrowed (see BorrowAnchor): a channel handle borrows the generation of its voice.
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    [[nodiscard]] bool IsLive() const noexcept
    {
        return lifetime_ != nullptr && lifetime_->system != nullptr && lifetime_->generation == generation_;
    }
    // The live system; call only while IsLive.
    [[nodiscard]] FMOD::System& Native() const noexcept
    {
        return *lifetime_->system;
    }

    [[nodiscard]] double StreamBlockSeconds() const noexcept
    {
        return lifetime_ != nullptr ? lifetime_->streamBlockSeconds : PcmBlockStream::BlockSeconds;
    }
    [[nodiscard]] SeekablePcmOpener StreamReaderOpener() const
    {
        return lifetime_ != nullptr ? lifetime_->streamReaderOpener : SeekablePcmOpener{};
    }
    void Record(std::string line) const
    {
        if (lifetime_ != nullptr)
            lifetime_->records.push_back(std::move(line));
    }

    // Destroys the value on the backend's release thread, or here when there is no backend any more.
    template <class Value> void Release(Value value) const noexcept
    {
        if (lifetime_ != nullptr)
            lifetime_->release.Take(std::move(value));
    }

private:
    // Shared with the backend, which clears the system and advances the generation when it closes.
    std::shared_ptr<FmodSystemLifetime> lifetime_;
    std::uint64_t generation_{};
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

// Owns one native FMOD object (Sound, ChannelGroup, DSP) of one system generation and releases it
// once, unless System::close already freed it with its generation.
template <class Native>
class FmodHandle final
{
public:
    FmodHandle() noexcept = default;
    FmodHandle(Native* const object, FmodSystemGeneration system) noexcept
        : object_(object), system_(std::move(system))
    {
    }
    ~FmodHandle()
    {
        Reset();
    }
    FmodHandle(FmodHandle&& other) noexcept
        : object_(std::exchange(other.object_, nullptr)), system_(std::move(other.system_))
    {
    }
    FmodHandle& operator=(FmodHandle&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            object_ = std::exchange(other.object_, nullptr);
            system_ = std::move(other.system_);
        }
        return *this;
    }
    FmodHandle(const FmodHandle&) = delete;
    FmodHandle& operator=(const FmodHandle&) = delete;

    // Null after a move.
    [[nodiscard]] Native* Get() const noexcept
    {
        return object_;
    }
    [[nodiscard]] const FmodSystemGeneration& System() const noexcept
    {
        return system_;
    }
    [[nodiscard]] bool IsLive() const noexcept
    {
        return object_ != nullptr && system_.IsLive();
    }
    void Reset() noexcept
    {
        if (IsLive())
            static_cast<void>(object_->release());
        object_ = nullptr;
    }

private:
    // Owned: FMOD objects are released, not deleted (Reset), and only while their system generation lives.
    Native* object_{};
    FmodSystemGeneration system_;
};

// Releases an FMOD system. FmodAudioBackend::Shutdown closes the mixer first when it is initialized.
struct FmodSystemRelease final
{
    void operator()(FMOD::System* const system) const noexcept
    {
        static_cast<void>(system->release());
    }
};

class FmodAudioBackend final : public IAudioBackend
{
public:
    ~FmodAudioBackend() override;

    [[nodiscard]] std::optional<std::string> Initialize(
        const AudioConfig& config) override;
    void Update() override;
    [[nodiscard]] std::vector<std::string> TakeRecords() override;
    void FinishReleases() override;
    void Shutdown() noexcept override;

    [[nodiscard]] std::string_view Name() const noexcept override;
    [[nodiscard]] AudioOutputBackend RequestedOutput() const noexcept override;
    [[nodiscard]] AudioOutputBackend ActiveOutput() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetOutputBackend(
        AudioOutputBackend backend) override;

    [[nodiscard]] int DriverCount() const noexcept override;
    [[nodiscard]] const std::vector<AudioDeviceInfo>&
        OutputDrivers() const noexcept override;
    [[nodiscard]] std::optional<int> ActiveDriverIndex() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetOutputDriver(
        int driverIndex) override;
    [[nodiscard]] std::optional<std::string> UseDefaultOutputDriver() override;

    [[nodiscard]] std::optional<int> RequestedSampleRate() const noexcept override;
    [[nodiscard]] int SampleRate() const noexcept override;
    [[nodiscard]] std::uint32_t DspBufferLength() const noexcept override;
    [[nodiscard]] int DspBufferCount() const noexcept override;
    [[nodiscard]] double EstimatedDspLatencyMilliseconds() const noexcept override;
    [[nodiscard]] std::optional<std::string> SetSampleRate(
        int sampleRate) override;
    [[nodiscard]] std::optional<std::string> SetDspBufferSize(
        std::uint32_t bufferLength,
        int bufferCount) override;

    [[nodiscard]] std::uint64_t DspClock() const noexcept override;
    [[nodiscard]] AudioMixerClockEstimate EstimateDspClock(
        std::int64_t performanceCounterTicks) noexcept override;
    [[nodiscard]] std::variant<std::unique_ptr<IAudioBusBackend>, std::string> CreateBus(
        std::string_view name,
        IAudioBusBackend* parent) override;

    // Internal FMOD feature accessors. These are not selected for the
    // generated Client SDK and avoid friend-based coupling between the
    // backend and its clip/bus implementations.
    [[nodiscard]] FMOD::System* NativeSystem() const noexcept;
    [[nodiscard]] const std::shared_ptr<FmodSystemLifetime>&
        Lifetime() const noexcept;
    [[nodiscard]] bool IsMixerInitialized() const noexcept;
    // The mixer's thread calls it once per block, when the block is mixed.
    void OnBlockMixed(std::int64_t performanceCounterTicks, std::uint64_t dspClockAfterBlock,
                      std::span<const float> samples, std::uint32_t channels) noexcept;

private:
    // The steps of Initialize after its checks: the reason the first failed step gave, or empty when all
    // succeeded. A failed step leaves what it opened for Shutdown.
    [[nodiscard]] std::optional<std::string> OpenConfiguredSystem(const AudioConfig& config);
    [[nodiscard]] std::optional<std::string> CreateSystem();
    [[nodiscard]] std::optional<std::string> InitializeMixer(
        AudioOutputBackend output,
        std::optional<int> sampleRate,
        std::uint32_t bufferLength,
        int bufferCount,
        std::optional<int> driverIndex);
    [[nodiscard]] std::optional<std::string> RestartMixer(
        std::optional<int> sampleRate,
        std::uint32_t bufferLength,
        int bufferCount);
    // Puts the last requested output back after a switch FMOD did not honour; the switch's failure with how the
    // restore went.
    [[nodiscard]] std::string RestoreOutputAfterFailedSwitch(
        AudioOutputBackend previousRequestedOutput,
        const std::string& switchError);
    [[nodiscard]] std::optional<std::string> EnumerateCurrentDrivers();
    void FollowDeviceListChange();
    void RefreshRuntimeState() noexcept;
    void InvalidateNativeObjects() noexcept;
    // Before System::close: releases the clock probe, invalidates this generation's objects and
    // forgets the master group, in that order.
    void DetachNativeObjects() noexcept;
    // DetachNativeObjects, then System::close; the mixer is no longer initialized either way.
    [[nodiscard]] FMOD_RESULT CloseMixer() noexcept;
    void ResetMixerClock() noexcept;
    void AttachMixerClockProbe() noexcept;
    void ReleaseMixerClockProbe() noexcept;

    // Null until CreateSystem and after Shutdown, which closes the mixer before this releases the system.
    std::unique_ptr<FMOD::System, FmodSystemRelease> system_;
    // The system's own master group: FMOD owns it and frees it with system_.
    FMOD::ChannelGroup* masterChannelGroup_{};
    // Records every mixed block for EstimateDspClock. The estimator is a
    // member so it outlives the probe DSP, which is released before close.
    FmodHandle<FMOD::DSP> mixerClockProbe_;
    AudioMixerClockEstimator mixerClock_;
    // Borrowed from AudioConfig, which says it outlives this; the probe is released before it is forgotten.
    IAudioMixObserver* mixObserver_{};
    // Shared with every native object's FmodSystemGeneration: they can outlive a Shutdown or a new Initialize and
    // must still see that their generation is gone.
    std::shared_ptr<FmodSystemLifetime> lifetime_;
    AudioOutputBackend requestedOutput_{AudioOutputBackend::Automatic};
    AudioOutputBackend activeOutput_{AudioOutputBackend::NoSound};
    int driverCount_{};
    std::optional<int> activeDriverIndex_;
    std::vector<AudioDeviceInfo> currentDrivers_;
    std::optional<int> requestedSampleRate_;
    int sampleRate_{};
    std::uint32_t dspBufferLength_{};
    int dspBufferCount_{};
    int maxVirtualChannels_{256};
    // The borrowed HWND for a later switch to ASIO. Run shuts the audio system down, which clears
    // it, before it destroys the window.
    void* nativeWindowHandle_{};
    bool initialized_{};
    // Set by the FMOD device-list callback during System::update; the system user data points here.
    bool deviceListChanged_{};
    std::vector<std::string> records_;
};

} // namespace PhantomCore

#include "System/AudioSystem.h"

#include "Backend/Fmod/FmodAudioBackend.h"

#include <Windows.h>

#include <algorithm>
#include <utility>


namespace PhantomCore
{
std::unique_ptr<IAudioBackend> CreateFmodAudioBackend()
{
    return std::make_unique<FmodAudioBackend>();
}

AudioClip::AudioClip(
    AudioCreationKey<AudioSystem>,
    std::unique_ptr<IAudioClipBackend> implementation,
    std::shared_ptr<std::atomic_size_t> liveObjectCount)
    : implementation_(std::move(implementation)),
      liveObjectCount_(std::move(liveObjectCount))
{
    if (liveObjectCount_ != nullptr)
    {
        liveObjectCount_->fetch_add(1, std::memory_order_relaxed);
    }
}

AudioClip::~AudioClip()
{
    // Release the native sound before decrementing the count so mixer
    // reconfiguration cannot start while destruction is still in flight.
    implementation_.reset();
    if (liveObjectCount_ != nullptr)
    {
        liveObjectCount_->fetch_sub(1, std::memory_order_release);
    }
}

std::optional<std::string> AudioClip::PrepareTimeStretch(double rate)
{
    return implementation_->PrepareTimeStretch(rate);
}

bool AudioClip::IsValid() const noexcept
{
    return implementation_ != nullptr;
}

AudioClipStatus AudioClip::Poll()
{
    return implementation_->Poll();
}

bool AudioClip::CancelLoading() noexcept
{
    return implementation_->CancelLoading();
}

std::variant<std::uint64_t, std::string> AudioClip::GetDurationMicroseconds() const
{
    return implementation_->GetDurationMicroseconds();
}

std::optional<std::string> AudioClip::Play()
{
    auto voice = Play(AudioPlaybackSettings{}, nullptr);
    if (auto* const failed = std::get_if<std::string>(&voice))
        return std::move(*failed);
    return std::nullopt;
}

std::variant<std::unique_ptr<AudioVoice>, std::string> AudioClip::Play(
    const AudioPlaybackSettings& settings,
    AudioBus* const bus)
{
    IAudioBusBackend* const busImplementation =
        bus != nullptr ? bus->implementation_.get() : nullptr;
    auto voice = implementation_->Play(settings, busImplementation);
    if (auto* const failed = std::get_if<std::string>(&voice))
        return std::move(*failed);
    return std::make_unique<AudioVoice>(
        AudioCreationKey<AudioClip>{},
        std::get<std::unique_ptr<IAudioVoiceBackend>>(std::move(voice)),
        liveObjectCount_);
}

AudioSystem::~AudioSystem()
{
    Shutdown();
}

std::optional<std::string> AudioSystem::Initialize(
    const AudioConfig& config,
    const AudioBackendFactory backendFactory,
    const AudioClipBackendFactory clipFactory)
{
    Shutdown();

    const AudioBackendFactory selectedBackendFactory =
        backendFactory != nullptr
            ? backendFactory
            : &CreateFmodAudioBackend;
    clipFactory_ = clipFactory != nullptr
        ? clipFactory
        : (backendFactory == nullptr
            ? &CreateFmodAudioClipBackend
            : nullptr);
    liveObjectCount_ = std::make_shared<std::atomic_size_t>(0);

    const std::optional<std::string> exactError = InitializeExactBackend(config, selectedBackendFactory);
    if (!exactError)
        return std::nullopt;

    std::string combinedError = *exactError;
    // The outputs a backend may not have: ASIO without a driver, and holding a device alone on FMOD.
    const bool special = config.preferredBackend == AudioOutputBackend::Asio ||
        config.preferredBackend == AudioOutputBackend::WasapiExclusive;
    if (special && config.fallBackToWasapi)
    {
        AudioConfig fallback = config;
        fallback.preferredBackend = AudioOutputBackend::Wasapi;
        // Driver indices belong to one output API and cannot be reused
        // when falling back to another API.
        fallback.driverIndex.reset();
        const std::optional<std::string> fallbackError = InitializeExactBackend(fallback, selectedBackendFactory);
        if (!fallbackError)
            return std::nullopt;
        combinedError += " | WASAPI fallback: " + *fallbackError;
    }

    if (config.allowNoSoundFallback)
    {
        AudioConfig fallback = config;
        fallback.preferredBackend = AudioOutputBackend::NoSound;
        fallback.driverIndex.reset();
        const std::optional<std::string> fallbackError = InitializeExactBackend(fallback, selectedBackendFactory);
        if (!fallbackError)
            return std::nullopt;
        combinedError += " | no-sound fallback: " + *fallbackError;
    }

    clipFactory_ = nullptr;
    liveObjectCount_.reset();
    return combinedError;
}

std::vector<std::string> AudioSystem::TakeRecords()
{
    return backend_ != nullptr ? backend_->TakeRecords() : std::vector<std::string>{};
}

void AudioSystem::Update()
{
    if (backend_ != nullptr)
    {
        backend_->Update();
    }
    std::erase_if(retiredClips_, [](const auto& clip) {
        const AudioClipStatus status = clip->Poll();
        const AudioClipLoadState* const state = std::get_if<AudioClipLoadState>(&status);
        // Ready or failed: nothing native still runs.
        return state == nullptr || *state == AudioClipLoadState::Ready;
    });
}

void AudioSystem::RetireClip(std::shared_ptr<AudioClip> clip)
{
    if (clip)
        retiredClips_.push_back(std::move(clip));
}

void AudioSystem::DiscardClip(std::shared_ptr<AudioClip> clip) noexcept
{
    if (!clip)
        return;
    if (clip.use_count() == 1)
        static_cast<void>(clip->CancelLoading());
    // No memory to keep the clip ends the process (noexcept: std::terminate, then the crash dump).
    retiredClips_.push_back(std::move(clip));
}

void AudioSystem::ReleaseRetiredClips()
{
    retiredClips_.clear();
    if (backend_ != nullptr)
        backend_->FinishReleases();
}

void AudioSystem::Shutdown() noexcept
{
    // Finish retired native sound I/O while its loader/system is alive.
    // Closing FMOD first can wait on an unfinished async seek indefinitely.
    // Runtime retirement still polls; only final shutdown and ReleaseRetiredClips may wait here.
    retiredClips_.clear();
    if (backend_ != nullptr)
    {
        backend_->Shutdown();
        backend_.reset();
    }
    clipFactory_ = nullptr;
    liveObjectCount_.reset();
}

bool AudioSystem::IsInitialized() const noexcept
{
    return backend_ != nullptr;
}

std::string_view AudioSystem::BackendName() const noexcept
{
    return backend_ != nullptr ? backend_->Name() : "None";
}

AudioOutputBackend AudioSystem::RequestedOutput() const noexcept
{
    return backend_ != nullptr
        ? backend_->RequestedOutput()
        : AudioOutputBackend::NoSound;
}

AudioOutputBackend AudioSystem::ActiveOutput() const noexcept
{
    return backend_ != nullptr
        ? backend_->ActiveOutput()
        : AudioOutputBackend::NoSound;
}

std::optional<std::string> AudioSystem::SetOutputBackend(
    const AudioOutputBackend backend)
{
    if (backend_ == nullptr)
    {
        return "The audio system is not initialized.";
    }
    if (auto failed = backend_->SetOutputBackend(backend))
        return failed;
    return std::nullopt;
}

int AudioSystem::DriverCount() const noexcept
{
    return backend_ != nullptr ? backend_->DriverCount() : 0;
}

const std::vector<AudioDeviceInfo>&
AudioSystem::OutputDrivers() const noexcept
{
    static const std::vector<AudioDeviceInfo> empty;
    return backend_ != nullptr ? backend_->OutputDrivers() : empty;
}

std::optional<int> AudioSystem::ActiveDriverIndex() const noexcept
{
    return backend_ != nullptr ? backend_->ActiveDriverIndex() : std::nullopt;
}

std::optional<std::string> AudioSystem::SetOutputDriver(
    const int driverIndex)
{
    if (backend_ == nullptr)
    {
        return "The audio system is not initialized.";
    }
    if (auto failed = backend_->SetOutputDriver(driverIndex))
        return failed;
    return std::nullopt;
}

bool AudioSystem::ExclusiveOutputHeld() const noexcept
{
    return backend_ == nullptr || backend_->ExclusiveOutputHeld();
}

std::optional<std::string> AudioSystem::SetExclusiveOutputHeld(const bool held)
{
    if (backend_ == nullptr)
    {
        return "The audio system is not initialized.";
    }
    return backend_->SetExclusiveOutputHeld(held);
}

std::optional<std::string> AudioSystem::UseDefaultOutputDriver()
{
    if (backend_ == nullptr)
    {
        return "The audio system is not initialized.";
    }
    return backend_->UseDefaultOutputDriver();
}

std::optional<int> AudioSystem::RequestedSampleRate() const noexcept
{
    return backend_ != nullptr ? backend_->RequestedSampleRate() : std::nullopt;
}

int AudioSystem::SampleRate() const noexcept
{
    return backend_ != nullptr ? backend_->SampleRate() : 0;
}

std::uint32_t AudioSystem::DspBufferLength() const noexcept
{
    return backend_ != nullptr ? backend_->DspBufferLength() : 0;
}

int AudioSystem::DspBufferCount() const noexcept
{
    return backend_ != nullptr ? backend_->DspBufferCount() : 0;
}

double AudioSystem::EstimatedDspLatencyMilliseconds() const noexcept
{
    return backend_ != nullptr
        ? backend_->EstimatedDspLatencyMilliseconds()
        : 0.0;
}

std::optional<std::string> AudioSystem::SetSampleRate(
    const int sampleRate)
{
    if (auto failed = CanRestartMixer())
        return failed;
    if (auto failed = backend_->SetSampleRate(sampleRate))
        return failed;
    return std::nullopt;
}

std::optional<std::string> AudioSystem::SetDspBufferSize(
    const std::uint32_t bufferLength,
    const int bufferCount)
{
    if (!ChangesDspBufferWhilePlaying())
    {
        if (auto failed = CanRestartMixer())
            return failed;
    }
    if (auto failed = backend_->SetDspBufferSize(
            bufferLength,
            bufferCount))
        return failed;
    return std::nullopt;
}

AudioBufferLengths AudioSystem::DspBufferLengths() const noexcept
{
    return backend_ != nullptr ? backend_->DspBufferLengths() : AudioBufferLengths{};
}

bool AudioSystem::ChangesDspBufferWhilePlaying() const noexcept
{
    return backend_ != nullptr && backend_->KeepsSoundsThroughBufferChange();
}

bool AudioSystem::SupportsClockCorrection() const noexcept
{
    return backend_ != nullptr && backend_->SupportsClockCorrection();
}

bool AudioSystem::ClockCorrection() const noexcept
{
    return backend_ != nullptr && backend_->ClockCorrection();
}

std::optional<std::string> AudioSystem::SetClockCorrection(const bool corrects)
{
    if (backend_ == nullptr)
        return "The audio system is not initialized.";
    return backend_->SetClockCorrection(corrects);
}

std::uint64_t AudioSystem::DspClock() const noexcept
{
    return backend_ != nullptr ? backend_->DspClock() : 0;
}

AudioClockSnapshot AudioSystem::CaptureClockSnapshot() noexcept
{
    LARGE_INTEGER counter{};
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    if (ActiveOutput() == AudioOutputBackend::Offline)
    {
        const std::uint64_t mixed = DspClock();
        const int rate = std::max(SampleRate(), 1);
        const auto ticks = static_cast<std::int64_t>(mixed) * frequency.QuadPart / rate;
        return AudioClockSnapshot{mixed, rate, ticks, frequency.QuadPart, true};
    }
    QueryPerformanceCounter(&counter);
    const AudioMixerClockEstimate clock = backend_ != nullptr
        ? backend_->EstimateDspClock(counter.QuadPart)
        : AudioMixerClockEstimate{};
    return AudioClockSnapshot{
        clock.dspClock,
        SampleRate(),
        counter.QuadPart,
        frequency.QuadPart,
        clock.smoothed,
        backend_ != nullptr ? backend_->OutputLatencyFrames() : 0};
}

std::variant<std::unique_ptr<AudioClip>, std::string> AudioSystem::LoadSound(
    const std::filesystem::path& path,
    const AudioLoadMode loadMode)
{
    if (backend_ == nullptr)
    {
        return "The audio system is not initialized.";
    }
    if (clipFactory_ == nullptr)
    {
        return "The selected audio backend has no clip factory.";
    }

    auto implementation = clipFactory_(*backend_, path, loadMode);
    if (auto* const failed = std::get_if<std::string>(&implementation))
        return std::move(*failed);
    return std::make_unique<AudioClip>(
        AudioCreationKey<AudioSystem>{},
        std::get<std::unique_ptr<IAudioClipBackend>>(std::move(implementation)),
        liveObjectCount_);
}

std::variant<std::unique_ptr<AudioClip>, std::string> AudioSystem::LoadSound(
    const std::filesystem::path& path)
{
    return LoadSound(path, AudioLoadMode::Sample);
}

std::variant<std::unique_ptr<AudioBus>, std::string> AudioSystem::CreateBus(
    const std::string_view name,
    AudioBus* const parent)
{
    if (backend_ == nullptr)
    {
        return "The audio system is not initialized.";
    }

    IAudioBusBackend* const parentImplementation =
        parent != nullptr ? parent->implementation_.get() : nullptr;
    auto implementation = backend_->CreateBus(name, parentImplementation);
    if (auto* const failed = std::get_if<std::string>(&implementation))
        return std::move(*failed);
    return std::make_unique<AudioBus>(
        AudioCreationKey<AudioSystem>{},
        std::get<std::unique_ptr<IAudioBusBackend>>(std::move(implementation)),
        liveObjectCount_);
}

std::optional<std::string> AudioSystem::InitializeExactBackend(
    const AudioConfig& config,
    const AudioBackendFactory factory)
{
    if (backend_ != nullptr)
    {
        backend_->Shutdown();
        backend_.reset();
    }

    backend_ = factory != nullptr ? factory() : nullptr;
    if (backend_ == nullptr)
    {
        return "The audio backend factory returned null.";
    }

    // A backend is kept only when it initialized, so backend_ alone says whether the system is initialized.
    if (auto failed = backend_->Initialize(config))
    {
        backend_->Shutdown();
        backend_.reset();
        return failed;
    }
    return std::nullopt;
}

std::optional<std::string> AudioSystem::CanRestartMixer() const
{
    if (backend_ == nullptr)
    {
        return "The audio system is not initialized.";
    }
    if (liveObjectCount_ != nullptr &&
        liveObjectCount_->load(std::memory_order_acquire) != 0)
    {
        return "Release all Client-owned audio clips, voices, buses, and "
            "effects before changing "
            "the sample rate or DSP buffer size.";
    }
    return std::nullopt;
}

} // namespace PhantomCore

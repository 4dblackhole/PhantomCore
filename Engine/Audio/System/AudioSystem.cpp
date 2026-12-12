#include "System/AudioSystem.h"

#include "Backend/Fmod/FmodAudioBackend.h"

#include <Windows.h>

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

bool AudioClip::PrepareTimeStretch(double rate, std::string &error)
{
    return implementation_->PrepareTimeStretch(rate, error);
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

std::optional<std::uint64_t> AudioClip::GetDurationMicroseconds(std::string& errorMessage) const
{
    return implementation_->GetDurationMicroseconds(errorMessage);
}

bool AudioClip::Play(std::string& errorMessage)
{
    return Play(AudioPlaybackSettings{}, nullptr, errorMessage) != nullptr;
}

std::unique_ptr<AudioVoice> AudioClip::Play(
    const AudioPlaybackSettings& settings,
    AudioBus* const bus,
    std::string& errorMessage)
{
    IAudioBusBackend* const busImplementation =
        bus != nullptr ? bus->implementation_.get() : nullptr;
    std::unique_ptr<IAudioVoiceBackend> voice = implementation_->Play(
        settings,
        busImplementation,
        errorMessage);
    if (voice == nullptr)
    {
        return nullptr;
    }
    return std::make_unique<AudioVoice>(
        AudioCreationKey<AudioClip>{},
        std::move(voice),
        liveObjectCount_);
}

AudioSystem::~AudioSystem()
{
    Shutdown();
}

bool AudioSystem::Initialize(
    const AudioConfig& config,
    const AudioBackendFactory backendFactory,
    const AudioClipBackendFactory clipFactory,
    std::string& errorMessage)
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

    if (InitializeExactBackend(
            config,
            selectedBackendFactory,
            errorMessage))
    {
        return true;
    }

    std::string combinedError = errorMessage;
    if (config.preferredBackend == AudioOutputBackend::Asio &&
        config.fallBackToWasapi)
    {
        AudioConfig fallback = config;
        fallback.preferredBackend = AudioOutputBackend::Wasapi;
        // Driver indices belong to one output API and cannot be reused
        // when falling back to another API.
        fallback.driverIndex.reset();
        std::string fallbackError;
        if (InitializeExactBackend(
                fallback,
                selectedBackendFactory,
                fallbackError))
        {
            errorMessage.clear();
            return true;
        }
        combinedError += " | WASAPI fallback: " + fallbackError;
    }

    if (config.allowNoSoundFallback)
    {
        AudioConfig fallback = config;
        fallback.preferredBackend = AudioOutputBackend::NoSound;
        fallback.driverIndex.reset();
        std::string fallbackError;
        if (InitializeExactBackend(
                fallback,
                selectedBackendFactory,
                fallbackError))
        {
            errorMessage.clear();
            return true;
        }
        combinedError += " | no-sound fallback: " + fallbackError;
    }

    errorMessage = std::move(combinedError);
    clipFactory_ = nullptr;
    liveObjectCount_.reset();
    return false;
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
    try
    {
        retiredClips_.push_back(std::move(clip));
    }
    catch (...)
    {
        // Without memory for the list the clip is released here; its native work may then be waited for.
    }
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

bool AudioSystem::SetOutputBackend(
    const AudioOutputBackend backend,
    std::string& errorMessage)
{
    if (backend_ == nullptr)
    {
        errorMessage = "The audio system is not initialized.";
        return false;
    }
    if (!backend_->SetOutputBackend(backend, errorMessage))
    {
        return false;
    }
    return true;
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

bool AudioSystem::SetOutputDriver(
    const int driverIndex,
    std::string& errorMessage)
{
    if (backend_ == nullptr)
    {
        errorMessage = "The audio system is not initialized.";
        return false;
    }
    if (!backend_->SetOutputDriver(driverIndex, errorMessage))
    {
        return false;
    }
    return true;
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

bool AudioSystem::SetSampleRate(
    const int sampleRate,
    std::string& errorMessage)
{
    if (!CanRestartMixer(errorMessage))
    {
        return false;
    }
    if (!backend_->SetSampleRate(sampleRate, errorMessage))
    {
        return false;
    }
    return true;
}

bool AudioSystem::SetDspBufferSize(
    const std::uint32_t bufferLength,
    const int bufferCount,
    std::string& errorMessage)
{
    if (!CanRestartMixer(errorMessage))
    {
        return false;
    }
    if (!backend_->SetDspBufferSize(
            bufferLength,
            bufferCount,
            errorMessage))
    {
        return false;
    }
    return true;
}

std::uint64_t AudioSystem::DspClock() const noexcept
{
    return backend_ != nullptr ? backend_->DspClock() : 0;
}

AudioClockSnapshot AudioSystem::CaptureClockSnapshot() const noexcept
{
    LARGE_INTEGER counter{};
    LARGE_INTEGER frequency{};
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    const AudioMixerClockEstimate clock = backend_ != nullptr
        ? backend_->EstimateDspClock(counter.QuadPart)
        : AudioMixerClockEstimate{};
    return AudioClockSnapshot{
        clock.dspClock,
        SampleRate(),
        counter.QuadPart,
        frequency.QuadPart,
        clock.smoothed};
}

std::unique_ptr<AudioClip> AudioSystem::LoadSound(
    const std::filesystem::path& path,
    const AudioLoadMode loadMode,
    std::string& errorMessage)
{
    if (backend_ == nullptr)
    {
        errorMessage = "The audio system is not initialized.";
        return nullptr;
    }
    if (clipFactory_ == nullptr)
    {
        errorMessage = "The selected audio backend has no clip factory.";
        return nullptr;
    }

    std::unique_ptr<IAudioClipBackend> implementation =
        clipFactory_(*backend_, path, loadMode, errorMessage);
    if (implementation == nullptr)
    {
        return nullptr;
    }
    return std::make_unique<AudioClip>(
        AudioCreationKey<AudioSystem>{},
        std::move(implementation),
        liveObjectCount_);
}

std::unique_ptr<AudioClip> AudioSystem::LoadSound(
    const std::filesystem::path& path,
    std::string& errorMessage)
{
    return LoadSound(path, AudioLoadMode::Sample, errorMessage);
}

std::unique_ptr<AudioBus> AudioSystem::CreateBus(
    const std::string_view name,
    AudioBus* const parent,
    std::string& errorMessage)
{
    if (backend_ == nullptr)
    {
        errorMessage = "The audio system is not initialized.";
        return nullptr;
    }

    IAudioBusBackend* const parentImplementation =
        parent != nullptr ? parent->implementation_.get() : nullptr;
    std::unique_ptr<IAudioBusBackend> implementation =
        backend_->CreateBus(name, parentImplementation, errorMessage);
    if (implementation == nullptr)
    {
        return nullptr;
    }
    return std::make_unique<AudioBus>(
        AudioCreationKey<AudioSystem>{},
        std::move(implementation),
        liveObjectCount_);
}

bool AudioSystem::InitializeExactBackend(
    const AudioConfig& config,
    const AudioBackendFactory factory,
    std::string& errorMessage)
{
    if (backend_ != nullptr)
    {
        backend_->Shutdown();
        backend_.reset();
    }

    backend_ = factory != nullptr ? factory() : nullptr;
    if (backend_ == nullptr)
    {
        errorMessage = "The audio backend factory returned null.";
        return false;
    }

    // A backend is kept only when it initialized, so backend_ alone says whether the system is initialized.
    if (!backend_->Initialize(config, errorMessage))
    {
        backend_->Shutdown();
        backend_.reset();
        return false;
    }
    return true;
}

bool AudioSystem::CanRestartMixer(std::string& errorMessage) const
{
    if (backend_ == nullptr)
    {
        errorMessage = "The audio system is not initialized.";
        return false;
    }
    if (liveObjectCount_ != nullptr &&
        liveObjectCount_->load(std::memory_order_acquire) != 0)
    {
        errorMessage =
            "Release all Client-owned audio clips, voices, buses, and "
            "effects before changing "
            "the sample rate or DSP buffer size.";
        return false;
    }
    return true;
}

} // namespace PhantomCore

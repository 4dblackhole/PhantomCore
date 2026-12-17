#include "System/AudioPlaybackManager.h"

#include <limits>
#include <utility>


namespace PhantomCore
{
AudioPlaybackManager::StartBuses::StartBuses(std::shared_ptr<AudioBus> first) noexcept
{
    Start(std::move(first));
}

void AudioPlaybackManager::StartBuses::Start(std::shared_ptr<AudioBus> bus) noexcept
{
    slots_[next_] = std::move(bus);
    next_ = (next_ + 1) % SampleChannelRingSize;
}

AudioPlaybackManager::~AudioPlaybackManager()
{
    StopAll();
}

std::variant<AudioPlaybackId, std::string> AudioPlaybackManager::Play(
    std::shared_ptr<AudioClip> clip,
    const AudioPlaybackSettings& settings,
    std::shared_ptr<AudioBus> bus)
{
    const bool validClip = clip != nullptr && clip->IsValid();
    if (!validClip || (bus != nullptr && !bus->IsValid()))
    {
        return "Playback requires a valid clip and optional bus.";
    }
    if (!nextId_)
    {
        return "Audio playback IDs are exhausted.";
    }

    // Allocate the owning entry before starting native playback.
    const AudioPlaybackId id = *nextId_;
    const bool lastId = id == std::numeric_limits<AudioPlaybackId>::max();
    nextId_ = lastId ? std::nullopt : std::optional<AudioPlaybackId>(id + 1);
    auto [entry, inserted] = playbacks_.emplace(
        id, Playback{std::move(clip), StartBuses(bus), nullptr});
    static_cast<void>(inserted);
    // An entry without a voice is never kept: a failed Play, or memory running out on the way, takes it back.
    struct Unkept
    {
        std::map<AudioPlaybackId, Playback>& playbacks;
        std::map<AudioPlaybackId, Playback>::iterator entry;
        ~Unkept()
        {
            if (!entry->second.voice)
                playbacks.erase(entry);
        }
    } const unkept{playbacks_, entry};
    Playback& playback = entry->second;
    auto voice = playback.clip->Play(settings, bus.get());
    if (auto* const failed = std::get_if<std::string>(&voice))
        return std::move(*failed);
    playback.voice = std::get<std::unique_ptr<AudioVoice>>(std::move(voice));
    return id;
}

AudioVoice* AudioPlaybackManager::FindVoice(const AudioPlaybackId id) noexcept
{
    const auto entry = playbacks_.find(id);
    return entry == playbacks_.end() ? nullptr : entry->second.voice.get();
}

const AudioVoice* AudioPlaybackManager::FindVoice(
    const AudioPlaybackId id) const noexcept
{
    const auto entry = playbacks_.find(id);
    return entry == playbacks_.end() ? nullptr : entry->second.voice.get();
}

std::optional<std::string> AudioPlaybackManager::Restart(
    const AudioPlaybackId id,
    const AudioPlaybackSettings& settings,
    std::shared_ptr<AudioBus> bus)
{
    const auto entry = playbacks_.find(id);
    if (entry == playbacks_.end())
    {
        return "The audio playback ID is no longer active.";
    }
    if (bus != nullptr && !bus->IsValid())
    {
        return "Playback restart requires a valid optional bus.";
    }
    auto& playback = entry->second;
    std::optional<std::string> restartError;
    if (playback.voice->IsPlaying())
    {
        restartError = playback.voice->Restart(settings, bus.get());
        if (!restartError)
        {
            playback.buses.Start(std::move(bus));
            return std::nullopt;
        }
    }
    // The mixer may finish or steal a sample after IsPlaying. Recreate only
    // an ended voice; preserve errors on a still-controllable channel (a channel that started sounding meanwhile
    // has no restart error: the failure then has no reason).
    if (playback.voice->IsPlaying())
        return restartError.value_or(std::string{});
    auto replacement = playback.clip->Play(settings, bus.get());
    if (auto* const failed = std::get_if<std::string>(&replacement))
        return std::move(*failed);
    playback.voice = std::get<std::unique_ptr<AudioVoice>>(std::move(replacement));
    playback.buses = StartBuses(std::move(bus));
    return std::nullopt;
}

std::optional<std::string> AudioPlaybackManager::Stop(
    const AudioPlaybackId id)
{
    const auto entry = playbacks_.find(id);
    if (entry == playbacks_.end())
    {
        return "The audio playback ID is no longer active.";
    }
    AudioVoice& voice = *entry->second.voice;
    if (voice.IsPlaying())
    {
        auto failed = voice.Stop();
        if (failed && voice.IsPlaying())
            return failed;
    }
    playbacks_.erase(entry);
    return std::nullopt;
}

void AudioPlaybackManager::StopAll() noexcept
{
    for (auto& [id, playback] : playbacks_)
    {
        static_cast<void>(id);
        // A voice that does not stop is released with its entry below.
        if (playback.voice->IsPlaying())
            static_cast<void>(playback.voice->Stop());
    }
    playbacks_.clear();
}

void AudioPlaybackManager::Update()
{
    std::erase_if(playbacks_, [](const auto& entry)
    {
        // Progress async Play even for callers that only use the manager.
        // Prepared rhythm transports also poll explicitly before scheduling.
        static_cast<void>(entry.second.voice->PreparationState());
        return !entry.second.voice->IsPlaying();
    });
}

std::size_t AudioPlaybackManager::PlaybackCount() const noexcept
{
    return playbacks_.size();
}

} // namespace PhantomCore

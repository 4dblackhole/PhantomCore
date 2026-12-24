#pragma once
// Audio feature (internal): the voice of a time-stretched clip, for a clip of any backend.

#include "System/AudioPlayback.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace PhantomCore
{
// Places are given in the source's time; the wrapped voice plays the stretched PCM, where a place is the source's
// divided by the rate.
class StretchedVoice final : public IAudioVoiceBackend
{
public:
    StretchedVoice(std::unique_ptr<IAudioVoiceBackend> voice, double rate, std::uint64_t duration, std::uint64_t physicalDuration)
        : voice_(std::move(voice)), rate_(rate), duration_(duration), physicalDuration_(physicalDuration) {}
    AudioPreparationStatus PreparationState() override { return voice_->PreparationState(); }
    bool IsPlaying() const noexcept override { return voice_->IsPlaying(); }
    std::optional<std::string> Restart(const AudioPlaybackSettings &settings, IAudioBusBackend *bus) override
    {
        if (settings.startPositionMicroseconds >= duration_) return "Source position is past the clip end.";
        auto mapped = settings;
        mapped.startPositionMicroseconds = std::min(static_cast<std::uint64_t>(settings.startPositionMicroseconds / rate_), physicalDuration_ - 1);
        return voice_->Restart(mapped, bus);
    }
    std::optional<std::string> Stop() override { return voice_->Stop(); }
    std::optional<std::string> SetPaused(bool v) override { return voice_->SetPaused(v); }
    std::optional<std::string> SetVolume(float v) override { return voice_->SetVolume(v); }
    std::optional<std::string> SetPitch(float v) override { return voice_->SetPitch(v); }
    std::optional<std::string> SetDelay(std::uint64_t a, std::optional<std::uint64_t> b) override { return voice_->SetDelay(a, b); }
private:
    std::unique_ptr<IAudioVoiceBackend> voice_;
    double rate_;
    std::uint64_t duration_, physicalDuration_;
};
} // namespace PhantomCore

#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <vector>
// Offline fixed-rate conversion. Output sample zero shares the source origin.
namespace PhantomCore
{
// The frames TimeStretchPcm makes of `frames` source frames: round(frames / playbackRate).
[[nodiscard]] std::uint64_t TimeStretchedFrames(std::uint64_t frames, double playbackRate) noexcept;

// Returns no PCM when stop is requested before the conversion finishes: cancellation is an expected outcome,
// not an error. Contract: whole frames of 1..32 channels at a known sample rate, none missing, and a playback rate of
// 0.5..2.0.
[[nodiscard]] std::optional<std::vector<float>> TimeStretchPcm(std::span<const float> source, std::uint32_t channels,
                                                 std::uint32_t sampleRate, double playbackRate, std::stop_token stop);

} // namespace PhantomCore

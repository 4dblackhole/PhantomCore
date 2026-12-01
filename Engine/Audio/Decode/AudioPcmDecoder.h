#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>

// Interleaved float PCM in source sample frames. Codec priming/padding is
// handled by the decoder; intentional silence remains part of the source.
// The first callback supplies format with an empty span. Spans are borrowed
// only for the callback. Cancellation stops between bounded PCM chunks.
namespace PhantomCore
{
using AudioPcmConsumer = std::function<void(
    std::uint32_t channels, std::uint32_t sampleRate, std::span<const float> samples)>;

// Independent of AudioSystem/device lifetime; suitable for analysis workers.
// A file that cannot be opened (missing, locked, no access) is expected: the
// reason is returned and consume is never called. Throws std::runtime_error on
// codec/format errors in the data. A cancelled read returns nothing and may
// have delivered a prefix; callers must discard it rather than publish it.
[[nodiscard]] std::optional<std::string> TryDecodeAudioPcm(const std::filesystem::path& path,
                                                         std::stop_token stop, const AudioPcmConsumer& consume);
// The same, throwing the reason a file cannot be opened as std::runtime_error too.
void DecodeAudioPcm(const std::filesystem::path& path,
                    std::stop_token stop, const AudioPcmConsumer& consume);

} // namespace PhantomCore

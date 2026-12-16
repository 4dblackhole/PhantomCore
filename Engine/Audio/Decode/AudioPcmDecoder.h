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
// A file that cannot be opened (missing, locked, no access) or whose data does
// not decode is expected: the reason is returned. An unopened file never calls
// consume; data that stops decoding may have delivered a prefix. A cancelled
// read returns nothing and may have delivered a prefix too. Callers discard a
// prefix rather than publish it. `consume` is required (a contract).
[[nodiscard]] std::optional<std::string> TryDecodeAudioPcm(const std::filesystem::path& path,
                                                         std::stop_token stop, const AudioPcmConsumer& consume);

} // namespace PhantomCore

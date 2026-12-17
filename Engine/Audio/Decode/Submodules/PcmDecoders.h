#pragma once
#include "Decode/AudioPcmDecoder.h"
#include "Decode/SeekablePcm.h"

#include <optional>
#include <string>
#include <variant>

namespace PhantomCore
{
// Each returns why the file does not open or decode as its codec; nothing when it decoded or was stopped.
[[nodiscard]] std::optional<std::string> DecodeMp3(const std::filesystem::path& path, std::stop_token stop,
                                                   const AudioPcmConsumer& consume);
[[nodiscard]] std::optional<std::string> DecodeVorbis(const std::filesystem::path& path, std::stop_token stop,
                                                      const AudioPcmConsumer& consume);
[[nodiscard]] std::optional<std::string> DecodeMediaFoundation(const std::filesystem::path& path, std::stop_token stop,
                                                               const AudioPcmConsumer& consume);

// The reader, or why the file does not open as its codec.
[[nodiscard]] std::variant<std::unique_ptr<ISeekablePcm>, std::string> OpenSeekableMp3(
    const std::filesystem::path& path, std::stop_token stop);
[[nodiscard]] std::variant<std::unique_ptr<ISeekablePcm>, std::string> OpenSeekableVorbis(
    const std::filesystem::path& path, std::stop_token stop);

} // namespace PhantomCore

#pragma once
#include "Decode/AudioPcmDecoder.h"
#include "Decode/SeekablePcm.h"

namespace PhantomCore
{
void DecodeMp3(const std::filesystem::path& path, std::stop_token stop,
               const AudioPcmConsumer& consume);
void DecodeVorbis(const std::filesystem::path& path, std::stop_token stop,
                  const AudioPcmConsumer& consume);
void DecodeMediaFoundation(const std::filesystem::path& path, std::stop_token stop,
                           const AudioPcmConsumer& consume);

// Throw std::runtime_error for a file that does not open as its codec.
[[nodiscard]] std::unique_ptr<ISeekablePcm> OpenSeekableMp3(const std::filesystem::path& path, std::stop_token stop);
[[nodiscard]] std::unique_ptr<ISeekablePcm> OpenSeekableVorbis(const std::filesystem::path& path, std::stop_token stop);

} // namespace PhantomCore

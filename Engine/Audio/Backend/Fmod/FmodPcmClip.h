#pragma once
#include "FmodAudioBackend.h"

namespace PhantomCore
{
[[nodiscard]] std::variant<std::unique_ptr<IAudioClipBackend>, std::string> CreateFmodPcmClip(
    FmodAudioBackend& backend, const std::filesystem::path& path,
    AudioLoadMode mode);

} // namespace PhantomCore

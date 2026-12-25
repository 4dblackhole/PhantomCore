#pragma once

#include "Video/VideoFile.h"

#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace PhantomCore::VideoDetail
{
struct EncodeFailure
{
    HRESULT result{};
    std::string_view step; // Static text.
};
// Empty when the step succeeded.
using EncodeStep = std::optional<EncodeFailure>;
// The sound of a file is stereo: its samples come in pairs.
inline constexpr std::uint32_t SoundChannels = 2;

// One MP4 file through the Media Foundation sink writer. Used on one thread inside a MediaRuntime. After a step fails
// the file cannot go on.
class Mp4Encoder final
{
public:
    [[nodiscard]] EncodeStep Open(const std::filesystem::path& path, const VideoFileSettings& settings);
    // The next frame: tightly packed RGBA rows of the settings' size.
    [[nodiscard]] EncodeStep WriteFrame(std::span<const std::uint8_t> rgba);
    // The next interleaved stereo samples, in whole frames (SoundChannels each).
    [[nodiscard]] EncodeStep WriteSound(std::span<const float> samples);
    // Completes the file and closes it.
    [[nodiscard]] EncodeStep Close();

private:
    [[nodiscard]] EncodeStep AddVideoStream(const VideoFileSettings& settings);
    [[nodiscard]] EncodeStep AddSoundStream(const VideoFileSettings& settings);

    Microsoft::WRL::ComPtr<IMFSinkWriter> writer_;
    std::uint32_t sourceWidth_{};
    // The stored, even size.
    std::uint32_t width_{}, height_{};
    std::uint32_t framesPerSecond_{}, soundSampleRate_{};
    DWORD videoStream_{}, soundStream_{};
    std::uint64_t frames_{};
    std::uint64_t soundFrames_{};
};
} // namespace PhantomCore::VideoDetail

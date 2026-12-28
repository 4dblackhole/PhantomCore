#pragma once

#include "Rendering/ImageReadback.h"
#include "Window/WindowControl.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

// Video files the engine writes: MP4 with H.264 pictures and AAC stereo sound, made by the encoders in Windows.
// A file is written under a temporary name in the same folder and then renamed, so the final path never holds a
// half-written file and an existing file is never replaced.
namespace PhantomCore
{
struct VideoFileSettings final
{
    std::filesystem::path path;
    // The size of every frame. H.264 stores even sizes, so an odd side loses its last row or column.
    WindowResolution size;
    std::uint32_t framesPerSecond{60};
    std::uint32_t videoBitsPerSecond{16'000'000};
    // 44100 or 48000.
    std::uint32_t soundSampleRate{48'000};
};

enum class VideoFileOutcome : std::uint8_t
{
    Saved,
    // The file was not written; errorCode and step say why.
    Failed,
    // Cancel, or the writer went before End.
    Cancelled,
};

struct VideoFileResult final
{
    VideoFileOutcome outcome{VideoFileOutcome::Failed};
    // The HRESULT of the step that failed; 0 unless outcome is Failed.
    std::int32_t errorCode{};
    // What failed, in English, for logs; empty unless outcome is Failed. It views static text.
    std::string_view step;
};

// A picture for one video frame, already completed: IOffscreenRenderer::RenderImage's, or a FrameImage of the caller's
// own pixels. Shared because one picture may stand in several frames and the writer's thread reads it after the caller
// let go. The writer lets its copy go when the frame is written, which is when a picture nobody else holds gives its
// buffer back to the renderer.
using VideoPicture = std::shared_future<FrameImage>;

// Writes one video file on a thread of its own: it takes frames and sound in the order they play, and the caller polls
// how far it is. Every call belongs to the thread that made it.
class VideoFileWriter final
{
public:
    // Frames that may wait at once. Each keeps its picture, and with it the renderer's buffer, so the caller stops
    // drawing while TakesFrame is false.
    static constexpr std::size_t MaxWaitingFrames = 8;

    // Settings that cannot describe a video (no size, no rate) are a broken contract.
    explicit VideoFileWriter(VideoFileSettings settings);
    // Cancels a file that has not ended and waits for the thread, at most for the frame it is writing.
    ~VideoFileWriter();
    VideoFileWriter(const VideoFileWriter&) = delete;
    VideoFileWriter& operator=(const VideoFileWriter&) = delete;

    [[nodiscard]] bool TakesFrame() const noexcept;
    // The next frame. A picture that is not completed or not of the file's size is a broken contract.
    void AddFrame(VideoPicture picture);
    // The next frame as a mix of two pictures: `share` (0..1) of `to` over `from`.
    void AddMixedFrame(VideoPicture from, VideoPicture to, float share);
    // The next sound: interleaved stereo samples. Give a frame's sound before the frame, so the two stay together.
    // Samples that are not whole stereo frames (an odd count) are a broken contract.
    void AddSound(std::span<const float> samples);
    // Nothing more comes: the file is completed and gets its name.
    void End();
    // Stops and removes what was written. Result tells when.
    void Cancel() noexcept;

    // Empty until the file has ended.
    [[nodiscard]] std::optional<VideoFileResult> Result() const noexcept;
    [[nodiscard]] std::uint64_t WrittenFrames() const noexcept;

private:
    class Worker;
    std::unique_ptr<Worker> worker_;
};

} // namespace PhantomCore

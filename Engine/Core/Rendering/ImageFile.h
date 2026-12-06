#pragma once

#include "Rendering/ImageReadback.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <utility>

// Image files the engine writes: PNG, colour without alpha. A file is written under a temporary name in the same
// folder and then renamed, so the final path never holds a half-written file and an existing file is never replaced.
namespace PhantomCore
{
enum class ImageFileOutcome : std::uint8_t
{
    Saved,
    // The file was not written; errorCode and step say why.
    Failed,
    // The frame was not submitted (resize, lost device, a failed Render), so there was nothing to write.
    Cancelled,
    // Too many frame image files were still being written (MaxPendingFrameImageFiles); nothing was read.
    Busy,
};

struct ImageFileResult final
{
    ImageFileOutcome outcome{ImageFileOutcome::Failed};
    // The HRESULT of the step that failed (examples in the engine's Docs/ImageReadback.md); 0 unless outcome is
    // Failed.
    std::int32_t errorCode{};
    // What failed, in English, for logs; empty unless outcome is Failed. It views static text, so a result is made
    // without allocating, even when a failure comes from running out of memory.
    std::string_view step;
};

// Frame image files being written at one time, from the request to the end of writing. A request past it ends Busy.
inline constexpr std::uint32_t MaxPendingFrameImageFiles = 4;

// How one requested frame image file ended. The engine fills it on its writer thread; the caller polls Finished.
class ImageFileSave final
{
public:
    // True once the save has ended, whatever the outcome.
    [[nodiscard]] bool Finished() const noexcept
    {
        return finished_.load(std::memory_order_acquire);
    }
    // Valid only after Finished.
    [[nodiscard]] const ImageFileResult& Result() const noexcept
    {
        return result_;
    }

private:
    friend class FrameImageReadbackQueue;
    friend class FrameImageFileWriter;
    void Finish(ImageFileResult result) noexcept
    {
        result_ = std::move(result);
        finished_.store(true, std::memory_order_release);
    }

    ImageFileResult result_;
    std::atomic<bool> finished_{};
};

// Writes image as a PNG at path on the calling thread, creating missing parent folders. The alpha channel is dropped.
// Expected failures (disk full, no permission, the file exists) are returned, not thrown.
[[nodiscard]] ImageFileResult SaveImageFile(const RgbaImage& image, const std::filesystem::path& path);

} // namespace PhantomCore

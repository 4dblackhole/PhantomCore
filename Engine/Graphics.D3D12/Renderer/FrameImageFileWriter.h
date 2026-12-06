#pragma once

#include "Rendering/ImageFile.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

// Writes completed frame readbacks as image files on its own thread, so the PNG encoding and the read of the
// readback memory stay off the render loop. FrameImageReadbackQueue owns one as a value member.
namespace PhantomCore
{
// One completed readback to write: its buffer has passed its frame fence.
struct FrameImageFileJob final
{
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::filesystem::path path;
    // Shared with the caller that requested the file: the caller polls it, this writer finishes it, and either may
    // drop it first.
    std::shared_ptr<ImageFileSave> save;
};

class FrameImageFileWriter final
{
public:
    FrameImageFileWriter() = default;
    // Takes no new job, writes every queued one and then joins: a requested file is not dropped at shutdown.
    ~FrameImageFileWriter() = default;
    FrameImageFileWriter(const FrameImageFileWriter&) = delete;
    FrameImageFileWriter& operator=(const FrameImageFileWriter&) = delete;

    // Counts one more file from request to the end of writing; false (and nothing counted) at
    // MaxPendingFrameImageFiles.
    [[nodiscard]] bool TryReserve() noexcept;
    // Ends a counted file that will not be written (cancelled, its buffer not made) and finishes save with result.
    void Abandon(ImageFileSave& save, ImageFileResult result, Microsoft::WRL::ComPtr<ID3D12Resource> buffer) noexcept;
    // The readback buffer a finished job left behind when it has bufferSize bytes; null otherwise.
    [[nodiscard]] Microsoft::WRL::ComPtr<ID3D12Resource> TakeIdleBuffer(std::uint64_t bufferSize) noexcept;
    // Queues a counted file for the writer thread, which starts with the first job. When the thread cannot start or
    // the queue cannot grow, the save ends Failed at once.
    void Enqueue(FrameImageFileJob job) noexcept;

private:
    void Run(std::stop_token stop);
    // The next queued job, waiting for one; empty once a stop was requested and the queue is empty.
    [[nodiscard]] std::optional<FrameImageFileJob> TakeJob(const std::stop_token& stop);
    // Writes job and finishes its save; a thrown exception fails the file instead of ending the thread.
    void WriteJob(FrameImageFileJob& job, HRESULT apartment) noexcept;
    // Ends a counted file: its buffer may be kept for the next one, then save is finished.
    void Finish(ImageFileSave& save, ImageFileResult result, Microsoft::WRL::ComPtr<ID3D12Resource> buffer) noexcept;

    // Guards everything below except thread_.
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::deque<FrameImageFileJob> jobs_;
    // One buffer kept from the last finished file, so a single screenshot at a time allocates nothing after the first.
    Microsoft::WRL::ComPtr<ID3D12Resource> idle_;
    std::uint32_t pending_{};
    // Declared last: it is stopped and joined before the members it uses are destroyed.
    std::jthread thread_;
};

} // namespace PhantomCore

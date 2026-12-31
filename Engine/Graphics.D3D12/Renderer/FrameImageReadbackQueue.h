#pragma once

#include "Renderer/FrameImageFileWriter.h"
#include "Renderer/ReadbackBufferPool.h"
#include "System/Borrowed.h"
#include "Rendering/ImageFile.h"
#include "Rendering/ImageReadback.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <vector>

// Internal readback storage follows the renderer's existing frame-resource fences.
// The renderer completes a slot only after its normal frame wait or full GPU wait.
namespace PhantomCore
{
class FrameImageReadbackQueue final
{
public:
    FrameImageReadbackQueue(ID3D12Device& device, std::uint32_t frameCount);
    // Saves still waiting for their frame end Cancelled; files already handed to the writer are written first.
    ~FrameImageReadbackQueue();
    FrameImageReadbackQueue(const FrameImageReadbackQueue&) = delete;
    FrameImageReadbackQueue& operator=(const FrameImageReadbackQueue&) = delete;

    void BeginFrame(std::uint32_t frameIndex, std::uint64_t renderIndex, ID3D12Resource& target);
    [[nodiscard]] std::shared_future<RgbaImage> Request(std::uint64_t renderIndex);
    // The frame's image read in its readback buffer, which comes out of the pool of such buffers and goes back when
    // the image is let go. Repeated requests share a result.
    [[nodiscard]] std::shared_future<FrameImage> RequestFrameImage(std::uint64_t renderIndex);
    // Releases the buffers no frame image holds, and those that come back until the next RequestFrameImage.
    void ReleaseIdleFrameImageBuffers() noexcept { frameImages_->ReleaseIdle(); }
    [[nodiscard]] OffscreenImageBuffers FrameImageBuffers() const noexcept { return frameImages_->Count(); }
    // The frame's image written as a PNG at path by the writer thread. A save past MaxPendingFrameImageFiles, or
    // whose readback buffer cannot be made, is returned already finished.
    [[nodiscard]] std::shared_ptr<const ImageFileSave> RequestFile(std::uint64_t renderIndex,
                                                                   std::filesystem::path path);
    void RecordCopy(ID3D12GraphicsCommandList& commands);
    void MarkSubmitted() noexcept;
    void CompleteFrame(std::uint32_t frameIndex);
    void CompleteAll();
    // The renderer lends the queue to its frame context for the frame's image requests.
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept { return borrows_; }

private:
    // A readback buffer laid out for the frame's back buffer.
    struct Readback final
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        std::uint64_t bufferSize{};
        std::uint32_t width{};
        std::uint32_t height{};
    };
    struct PendingImage final
    {
        Readback readback;
        RgbaImage image;
        std::promise<RgbaImage> promise;
        std::shared_future<RgbaImage> future;
    };
    struct PendingFrameImage final
    {
        // readback.buffer stays empty: the buffer is the pool's.
        Readback readback;
        PooledReadback buffer;
        std::promise<FrameImage> promise;
        std::shared_future<FrameImage> future;
    };
    struct PendingFile final
    {
        Readback readback;
        std::filesystem::path path;
        // Shared with the caller (see FrameImageFileJob::save).
        std::shared_ptr<ImageFileSave> save;
    };
    // What one frame-ring slot asked for, completed after that slot's fence wait.
    struct FrameRequests final
    {
        std::optional<PendingImage> image;
        std::optional<PendingFrameImage> frameImage;
        std::vector<PendingFile> files;
        bool submitted{};
    };

    void RequireRecording(std::uint64_t renderIndex) const;
    // The footprint of the frame's back buffer; buffer is left empty.
    [[nodiscard]] Readback Layout() const;
    // A new readback buffer of bufferSize bytes; the failure is returned.
    [[nodiscard]] HRESULT CreateBuffer(Readback& readback) const;
    // As CreateBuffer; the failure is thrown.
    void RequireBuffer(Readback& readback) const;
    [[nodiscard]] PendingImage CreatePendingImage() const;
    [[nodiscard]] PendingFrameImage CreatePendingFrameImage() const;
    // Gives the image of a frame whose copy is done, or the failure, to those who asked for it.
    static void Complete(PendingFrameImage& pending);
    // False when the completed buffer cannot be mapped.
    [[nodiscard]] static bool CopyPixels(PendingImage& pending);

    // Borrowed: D3D12Renderer owns the device and destroys this queue first.
    ID3D12Device& device_; // style-allow(reference-member): a COM object has no anchor; as said above
    // Declared before frames_ so it outlives the saves the slots still hold.
    FrameImageFileWriter writer_;
    // Shared with the frame images, which know it weakly (PooledReadback): an image let go on another thread gives
    // its buffer back while this queue lives, and only releases it afterwards.
    const std::shared_ptr<ReadbackBufferPool> frameImages_{std::make_shared<ReadbackBufferPool>()};
    std::vector<FrameRequests> frames_;
    // The back buffer of the frame being recorded; borrowed from BeginFrame to RecordCopy.
    ID3D12Resource* target_{};
    std::uint32_t frameIndex_{};
    std::uint64_t renderIndex_{};
    bool recording_{};
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

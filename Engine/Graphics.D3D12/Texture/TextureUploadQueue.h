#pragma once

#include "Renderer/FrameDrawRecord.h"
#include "Renderer/MappedBuffer.h"
#include "System/UniqueHandle.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace PhantomCore
{
namespace D3D12Detail
{
    // Copies of image pixels to the GPU, gathered into one command list and submitted together. The renderer submits
    // them before the frame that may draw them; both go to one queue, which orders the draws after the copies. Making
    // a command list and an upload buffer costs far more than a small image's copy, so every image of a batch shares
    // them and a finished batch's are used again. Used on the renderer's owner thread only.
    class TextureUploadQueue final
    {
    public:
        // Room for one image's rows in an upload buffer, valid until the batch it belongs to is submitted.
        struct Space final
        {
            ID3D12Resource* buffer{}; // Borrowed from the batch, which keeps it until the GPU has read it.
            std::uint64_t offset{};
            std::span<std::byte> bytes;
        };

        TextureUploadQueue() = default;
        ~TextureUploadQueue() { Shutdown(); }
        TextureUploadQueue(const TextureUploadQueue&) = delete;
        TextureUploadQueue& operator=(const TextureUploadQueue&) = delete;

        // device, queue and frameDraws (or null) are the renderer's and outlive this until Shutdown.
        void Initialize(ID3D12Device& device, ID3D12CommandQueue& queue, FrameDrawRecorder* frameDraws);
        // Waits for the submitted batches. An open one was never submitted and is dropped.
        void Shutdown() noexcept;

        // Room at the alignment a texture copy needs, in the open batch (opened when there is none).
        [[nodiscard]] Space Allocate(std::uint64_t byteCount);
        // The open batch's command list. A caller finishes everything that can fail before it records, so the list
        // always holds whole copies whose textures the batch keeps.
        [[nodiscard]] ID3D12GraphicsCommandList& Commands();
        // The open batch holds these until the GPU has finished it: the sets its copies write to, and textures whose
        // slot a copy took.
        void Keep(std::shared_ptr<const void> destination);
        void Keep(Microsoft::WRL::ComPtr<ID3D12Resource> replacedTexture);

        // Submits the open batch, if any.
        void Submit();
        // Submits a batch that holds much without waiting for a frame to do it (a minimized window draws none).
        void SubmitIfLarge();
        // Releases what finished batches held and keeps their list and buffers for the next ones.
        void CollectCompleted();

    private:
        struct Page final
        {
            MappedBuffer buffer;
            std::uint64_t used{};
        };
        struct Recorder final
        {
            Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
            Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
        };
        struct Batch final
        {
            Recorder recorder;
            std::vector<Page> pages;
            // Shared with the sets' users: a set released before the GPU has written it lives until then.
            std::vector<std::shared_ptr<const void>> destinations;
            std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> replacedTextures;
            std::uint64_t byteCount{};
            // Empty until submitted, and when the signal failed; Shutdown signals once more before it waits.
            std::optional<std::uint64_t> fence;
        };

        [[nodiscard]] Batch& OpenBatch();
        [[nodiscard]] Recorder TakeRecorder();
        [[nodiscard]] Page TakePage(std::uint64_t byteCount);
        void Recycle(Batch& batch);

        ID3D12Device* device_{}; // Borrowed (see Initialize).
        ID3D12CommandQueue* queue_{}; // Borrowed, as device_.
        FrameDrawRecorder* frameDraws_{}; // Borrowed, as device_; null without a draw record.
        Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
        UniqueHandle fenceEvent_;
        std::uint64_t nextFenceValue_{1};
        std::optional<Batch> open_;
        std::deque<Batch> submitted_; // In fence order.
        std::vector<Recorder> idleRecorders_;
        std::vector<Page> idlePages_;
    };
}

} // namespace PhantomCore

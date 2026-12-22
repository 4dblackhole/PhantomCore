#pragma once

#include "Renderer/FrameDrawRecord.h"
#include "Texture/TextureManager.h"
#include <d3d12.h>
#include <memory>

// Native operations used by the engine's rendering implementation.
namespace PhantomCore
{
// MaxTexturesPerSet descriptors of the texture heap for a renderer that writes its own views into them (the
// glyph atlas), so that every pass samples through the one shader-visible heap.
struct TextureDescriptorBlock final
{
    // Shared with the heap's block pool, which takes the block back when the last copy goes away. The holder
    // keeps it until no recorded frame can read the block.
    std::shared_ptr<const void> lease;
    D3D12_CPU_DESCRIPTOR_HANDLE cpuStart{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpuStart{};
};

struct TextureRenderingBackend final
{
    // frameDraws: the renderer's draw record (it outlives the texture manager), or null.
    static void Initialize(TextureManager& textures, ID3D12Device& device,
                           ID3D12CommandQueue& commandQueue, D3D12Detail::FrameDrawRecorder* frameDraws);
    static void Shutdown(TextureManager& textures) noexcept;
    static void CollectCompletedUploads(TextureManager& textures);
    // Sends the image copies recorded so far to the queue. The renderer calls it before it submits a frame, whose
    // draws may read those images.
    static void SubmitUploads(TextureManager& textures);
    [[nodiscard]] static ID3D12DescriptorHeap* DescriptorHeap(
        const TextureManager& textures) noexcept;
    [[nodiscard]] static D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptorStart(
        const TextureManager& textures, const TextureSetHandle& textureSet);
    // Throws when every block of the heap is in use, as a texture set does.
    [[nodiscard]] static TextureDescriptorBlock AcquireDescriptorBlock(TextureManager& textures);
    static void BeginRenderTargetPass(TextureManager& textures,
        ID3D12GraphicsCommandList& commands, const RenderTargetTextureHandle& target,
        const Float4& clearColor);
    static void EndRenderTargetPass(TextureManager& textures,
        ID3D12GraphicsCommandList& commands, const RenderTargetTextureHandle& target);
};

} // namespace PhantomCore

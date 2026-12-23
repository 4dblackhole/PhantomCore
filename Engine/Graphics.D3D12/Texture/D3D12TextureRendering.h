#pragma once

#include "Renderer/FrameDrawRecord.h"
#include "Texture/ImageFileDecoding.h"
#include "Texture/TextureManager.h"
#include <d3d12.h>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <variant>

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
    // A slot for a texture whose pixels come later (FillTexture), with the info that texture will have: the first
    // slot of a new set (a null set), the next slot of a set, or a slot of it that is free again (index; the texture
    // it holds stays until the new one replaces it). Nothing may draw the slot before it is filled. Only a new set
    // can fail, with the reason TryLoadTextureSet gives while every block is taken.
    [[nodiscard]] static std::variant<TextureSetHandle, std::string> ReserveTexture(TextureManager& textures,
        const TextureSetHandle& textureSet, std::optional<std::size_t> index, const TextureInfo& info);
    // Uploads decoded pixels into a slot: a reserved one, or one no submitted frame samples any more. A texture the
    // device cannot make (no video memory for a large image) returns its reason and leaves the slot as it was; a
    // lost device throws.
    [[nodiscard]] static std::optional<std::string> FillTexture(TextureManager& textures,
        const TextureSetHandle& textureSet, std::size_t index, const D3D12Detail::DecodedImage& image);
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

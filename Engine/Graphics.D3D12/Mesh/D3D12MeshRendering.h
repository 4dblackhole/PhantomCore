#pragma once

#include "Renderer/FrameDrawRecord.h"
#include "Mesh/MeshRendering.h"
#include "Renderer/GraphicsBindings.h"
#include <d3d12.h>

// Device and frame recording operations belong to the engine backend.
namespace PhantomCore
{
struct MeshRenderingBackend final
{
    // frameDraws: the renderer's draw record (it outlives the meshes), or null.
    static void Initialize(MeshRenderSystem& meshes, ID3D12Device& device,
        ID3D12CommandQueue& queue, DXGI_FORMAT color, DXGI_FORMAT depth,
        D3D12Detail::FrameDrawRecorder* frameDraws);
    static void Shutdown(MeshRenderSystem& meshes) noexcept;
    [[nodiscard]] static ID3D12Device* Device(const MeshRenderSystem& meshes) noexcept;
    [[nodiscard]] static MaterialInstanceHandle CreatePremultipliedTextureMaterial(MeshRenderSystem& meshes);
    static void BeginFrame(MeshRenderSystem& meshes, std::uint32_t frameIndex);
    static void Flush(MeshRenderSystem& meshes, D3D12Detail::GraphicsBindings& bindings);
};

} // namespace PhantomCore

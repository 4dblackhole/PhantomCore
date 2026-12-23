#pragma once

#include "Mesh/MeshRendering.h"

// Development display: what the engine draws for developers and testers in place of something it could not draw.
// PHANTOMCORE_DEVELOPMENT_DISPLAY switches it; Directory.Build.props defines it for the Debug and QA configurations
// and nowhere else. A Release build has none of it: the classes here are empty there, so they make no texture and
// take no descriptor.
namespace PhantomCore::D3D12Detail
{
// The mark of a world Canvas plane whose render target found no descriptor (Visual2DRenderSystem::SubmitPlane):
// a striped texture that reads "NO SLOT", drawn on the plane until the target can be made. It is made with the
// renderer, while the heap still has room, and keeps its descriptor block for as long as the renderer lives: a
// mark made when it is needed would find no room either.
class PlaneWithoutTargetMark final
{
public:
#if defined(PHANTOMCORE_DEVELOPMENT_DISPLAY)
    void Create(MeshRenderSystem& meshes);
    void Release() noexcept;
    // Draws the mark on the plane that mesh covers under world.
    void Submit(MeshRenderSystem& meshes, const GpuMeshHandle& mesh, const Float4x4& world,
                const Float4x4& viewProjection) const;

private:
    // The material holds the mark's texture set. Empty before Create and after Release.
    MaterialInstanceHandle material_;
#else
    void Create(MeshRenderSystem&) noexcept {}
    void Release() noexcept {}
    void Submit(MeshRenderSystem&, const GpuMeshHandle&, const Float4x4&, const Float4x4&) const noexcept {}
#endif
};
} // namespace PhantomCore::D3D12Detail

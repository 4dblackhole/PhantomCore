#pragma once

// Internal D3D12 implementation of the public Visual2D rendering service.
// Client projects receive Visual2DRenderSystem and cannot access this
// backend's initialization or shutdown operations through PhantomCore.h.

#include "Diagnostics/EngineDiagnostics.h"
#include "Renderer/FrameDrawRecord.h"
#include "Renderer/FrameFence.h"
#include "Renderer/GraphicsBindings.h"
#include "Rendering/ReleasedImageCache.h"
#include "Visual2D/Visual2DRendering.h"

#include <d3d12.h>

#include <memory>
#include <vector>


namespace PhantomCore
{
class TextRenderSystem;

class D3D12Visual2DRenderer final : public Visual2DRenderSystem
{
public:
    // diagnostics (the run's sink, or the owning renderer's null sink; both outlive this renderer) gets one line for
    // each font that does not load.
    explicit D3D12Visual2DRenderer(IEngineDiagnosticSink& diagnostics);
    ~D3D12Visual2DRenderer() override;

    D3D12Visual2DRenderer(const D3D12Visual2DRenderer&) = delete;
    D3D12Visual2DRenderer& operator=(const D3D12Visual2DRenderer&) = delete;

    // frameFence is the owning renderer's; it outlives this renderer and is asked when an image slot is released or
    // wanted again.
    void Initialize(
        MeshRenderSystem& meshRendering,
        TextRenderSystem& textRendering,
        DXGI_FORMAT depthStencilFormat,
        D3D12Detail::FrameDrawRecorder* frameDraws,
        const D3D12Detail::FrameFence& frameFence,
        ReleasedImageLimits releasedImages);
    void Shutdown() noexcept;
    void BeginScreenFrame(std::uint64_t renderIndex, std::uint32_t frameIndex);
    void DrawScreen(D3D12Detail::GraphicsBindings& bindings, std::uint32_t frameIndex,
                    std::uint32_t width, std::uint32_t height);

    // The path forms stay visible beside the overrides.
    using Visual2DRenderSystem::LoadImageFile;
    using Visual2DRenderSystem::PrepareImages;
    [[nodiscard]] std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path, ImageFit fit) override;
    [[nodiscard]] ImagePreparationStatus PrepareImages(std::span<const ImageRequest> requests) override;
    void ReleasePreparedImages(std::span<const ImageRequest> requests) override;
    void ReleasePreparedFiles(std::span<const std::filesystem::path> paths) override;
    [[nodiscard]] std::optional<Size> GetImageSize(
        ImageHandle image) const noexcept override;
    [[nodiscard]] std::variant<ImageHandle, std::string> CreatePixelImage(
        std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba8) override;
    void ReleaseImage(ImageHandle image) noexcept override;
    [[nodiscard]] ReleasedImageStatistics ReleasedImages() const noexcept override;
    [[nodiscard]] std::uint64_t UnknownImageDraws() const noexcept override;
    void SubmitScreen(
        const Visual2DCanvas& canvas,
        const RenderContext& context,
        Point screenOrigin,
        std::uint32_t canvasZOrder) override;
    void SubmitPlane(
        const Visual2DCanvas& canvas,
        const RenderContext& context,
        const Float4x4& surfaceWorld,
        Size surfaceWorldSize,
        const Float4x4& viewProjection) override;
    [[nodiscard]] RenderTargetTextureHandle CreateCanvasRenderTarget(
        std::uint32_t width,
        std::uint32_t height) override;
    void RenderToTexture(
        const Visual2DCanvas& canvas,
        const RenderTargetTextureHandle& target,
        const RenderContext& context) override;

private:
    // Records the packets the caller collected into the texture pass slot.
    void RecordCanvasTexture(Size logicalSize,
        const RenderTargetTextureHandle& target, const RenderContext& context,
        bool flattenDepth);
    [[nodiscard]] bool IsInitialized() const noexcept;

    struct Impl;
    std::unique_ptr<Impl> implementation_;
};

} // namespace PhantomCore

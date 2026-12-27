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
    // each font that does not load and each image that fails after its handle was given.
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
    // Also uploads a frame's share of the images the worker has read, so this frame draws them.
    void BeginScreenFrame(std::uint64_t renderIndex, std::uint32_t frameIndex);
    // The same share while no frame is drawn (a minimized window), so a loading screen behind it still ends.
    void AdvanceImageLoads();
    void DrawScreen(D3D12Detail::GraphicsBindings& bindings, std::uint32_t frameIndex,
                    std::uint32_t width, std::uint32_t height);

    // The path forms stay visible beside the overrides.
    using Visual2DRenderSystem::LoadImageFile;
    [[nodiscard]] std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path, ImageFit fit) override;
    [[nodiscard]] std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path, ImageFit fit, const std::filesystem::path& fallback) override;
    [[nodiscard]] ImagePreparationStatus ImageStatus(ImageHandle image) const override;
    void FinishImageLoads() override;
    [[nodiscard]] std::optional<Size> GetImageSize(
        ImageHandle image) const noexcept override;
    [[nodiscard]] std::variant<ImageHandle, std::string> CreatePixelImage(
        std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba8) override;
    [[nodiscard]] std::variant<ImageHandle, std::string> CreateCanvasImage(
        const Visual2DCanvas& canvas, std::uint32_t width, std::uint32_t height) override;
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
    [[nodiscard]] std::variant<RenderTargetTextureHandle, std::string> CreateCanvasRenderTarget(
        std::uint32_t width,
        std::uint32_t height) override;
    void RenderToTexture(
        const Visual2DCanvas& canvas,
        const RenderTargetTextureHandle& target,
        const RenderContext& context) override;

private:
    // Draws the Canvas images made since the last frame, before the frame's first Canvas that may show them.
    void RecordCanvasImages(const RenderContext& context);
    // Records the packets the caller collected into the texture pass slot.
    void RecordCanvasTexture(Size logicalSize,
        const RenderTargetTextureHandle& target, const RenderContext& context,
        bool flattenDepth);
    [[nodiscard]] bool IsInitialized() const noexcept;

    struct Impl;
    std::unique_ptr<Impl> implementation_;
};

} // namespace PhantomCore

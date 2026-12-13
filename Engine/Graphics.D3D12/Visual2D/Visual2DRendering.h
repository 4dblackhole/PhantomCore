#pragma once

// Client-facing Visual2D rendering service. The engine owns one concrete
// backend and exposes only Canvas/resource operations through this contract.

#include "Visual2D/Visual2DCanvas.h"
#include "Texture/TextureManager.h"
#include "Rendering/RenderContext.h"

#include "../../Math/Math.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>


namespace PhantomCore
{
// Pixel images alive at once in one renderer; their texture slots are reused after release.
inline constexpr std::size_t MaxPixelImages = 128;

// The released file images a renderer still keeps (EngineConfig::releasedImages), for diagnostics and tests.
struct ReleasedImageStatistics final
{
    std::size_t images{};
    std::uint64_t bytes{};
    // How many loads so far took a kept image instead of reading its file.
    std::uint64_t hits{};
};

class Visual2DRenderSystem
{
public:
    virtual ~Visual2DRenderSystem() = default;

    Visual2DRenderSystem(const Visual2DRenderSystem&) = delete;
    Visual2DRenderSystem& operator=(const Visual2DRenderSystem&) = delete;
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    // Loads a PNG/WIC-supported image once and returns an opaque handle that can be assigned to a
    // SpriteVisualComponent or widget style, read just large enough to cover fit's screen pixels (ImageFitStep,
    // ImageFitExtent; {} keeps the file's size); its mip levels draw it smaller. The same path and step returns the
    // same handle until ReleaseImage releases it. A live image of the path that covers the step lends its texture
    // instead of reading again (ImageStepCovers); the step still gets its own handle, released on its own.
    // A file that is missing or does not decode is expected (user content): the decoder's reason is returned
    // and nothing is loaded or used up. A failing device or WIC itself still throws.
    // One virtual per operation: the path forms below are wrappers, so a backend overrides only these.
    [[nodiscard]] virtual std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path, ImageFit fit) = 0;
    // The file at its own size.
    [[nodiscard]] std::variant<ImageHandle, std::string> LoadImageFile(const std::filesystem::path& path)
    {
        return LoadImageFile(path, ImageFit{});
    }
    // Start/poll CPU decoding without waiting: pending, ready (the images can then be registered on the render
    // thread) or why one of them failed. A request is prepared at its fit's step and taken by LoadImageFile of
    // the same path and fit. A backend without a worker (a test fake) is always ready.
    [[nodiscard]] virtual ImagePreparationStatus PrepareImages(std::span<const ImageRequest>)
    {
        return ImagePreparation::Ready;
    }
    // Each file at its own size, as requests. Copying the paths costs what the requests' own path copies would;
    // the interface keeps no state for it (its fakes live on test stacks).
    [[nodiscard]] ImagePreparationStatus PrepareImages(const std::span<const std::filesystem::path> paths)
    {
        std::vector<ImageRequest> requests;
        requests.reserve(paths.size());
        for (const auto& path : paths)
            requests.push_back({path, {}});
        return PrepareImages(std::span<const ImageRequest>(requests));
    }
    // Drops prepared images nobody registered, for example when the Scene that asked for them ends. Each request
    // gets its own failures, so a broken image of one Scene never reaches the next one. Drops only each request's
    // own step.
    virtual void ReleasePreparedImages(std::span<const ImageRequest>)
    {
    }
    // The same for every step of each file, whatever fit it was prepared at.
    virtual void ReleasePreparedFiles(std::span<const std::filesystem::path>)
    {
    }

    // Returns the original decoded pixel extent for an image handle.
    // Empty for an invalid or expired handle. Sprite bounds remain
    // a Client presentation choice; this lets them preserve source aspect
    // ratios when scaling to a game-specific target width or height.
    [[nodiscard]] virtual std::optional<Size> GetImageSize(
        ImageHandle image) const noexcept = 0;

    // Creates an image from CPU pixels: tightly packed RGBA8 rows, top row first, exactly
    // width * height * 4 bytes (copied). Use it like a file image in sprites and draw packets.
    // Call on the engine thread (Initialize, Update or Render). It lives until ReleaseImage or
    // renderer shutdown. While MaxPixelImages slots are alive or still waiting for their frames
    // (see ReleaseImage) there is no room: the reason is returned and nothing is made. Throws
    // std::invalid_argument for an empty size or a wrong byte count. A backend without textures
    // (a test fake) returns an empty handle; draw nothing or fall back on that.
    [[nodiscard]] virtual std::variant<ImageHandle, std::string> CreatePixelImage(
        std::uint32_t, std::uint32_t, std::span<const std::uint8_t>)
    {
        return ImageHandle{};
    }
    // Releases an image made by CreatePixelImage or LoadImageFile; unknown handles are ignored.
    // Frames already submitted keep sampling it, so its slot is reused only after the GPU has finished
    // them and the frame being recorded (a pixel slot by a pixel image, a file slot by the next file load). Packets
    // that still name it after release draw nothing. A released file path loads again as a new handle.
    // Within the limits of EngineConfig::releasedImages the texture of a released file image is kept: loading the
    // path again takes it without reading the file, unless the file changed or is gone (ImageFileStamp).
    virtual void ReleaseImage(ImageHandle) noexcept
    {
    }
    // What is kept now. A backend that keeps nothing reports zeros.
    [[nodiscard]] virtual ReleasedImageStatistics ReleasedImages() const noexcept
    {
        return {};
    }
    // Image packets drawn so far that named a handle this renderer does not have: released, or never made. Each is a
    // lifetime bug in the caller (a sprite outlived the lease of its image), so tests expect 0. A backend without
    // textures counts nothing.
    [[nodiscard]] virtual std::uint64_t UnknownImageDraws() const noexcept
    {
        return 0;
    }

    // Renders a centered, Y-up Canvas at pixel size. screenOrigin remains
    // the Canvas panel's top-left point in Win32 screen pixels. A larger
    // Canvas Z-order places the complete tree in front of a smaller one.
    // Equal Z uses submission order. The engine snapshots the draw list and
    // composites rectangles, images and text in tree paint order at frame end.
    // Depth testing against world geometry uses bands clamped at Z 31.
    // Direct TextRenderSystem submissions follow all screen Canvases.
    virtual void SubmitScreen(
        const Visual2DCanvas& canvas,
        const RenderContext& context,
        Point screenOrigin = {},
        std::uint32_t canvasZOrder = 0) = 0;

    // Renders rectangles directly onto a finite local XY plane. Use
    // RenderToTexture plus a textured mesh when text or curvature is
    // required. Input mapping remains independent of either path.
    virtual void SubmitPlane(
        const Visual2DCanvas& canvas,
        const RenderContext& context,
        const Float4x4& surfaceWorld,
        Size surfaceWorldSize,
        const Float4x4& viewProjection) = 0;

    [[nodiscard]] virtual RenderTargetTextureHandle CreateCanvasRenderTarget(
        std::uint32_t width,
        std::uint32_t height) = 0;

    // Records an immediate off-screen pass. Rectangles, images, and
    // DirectWrite glyphs are rendered into target, transitioned to an
    // SRV, and can then be sampled by a curved mesh later in the frame.
    virtual void RenderToTexture(
        const Visual2DCanvas& canvas,
        const RenderTargetTextureHandle& target,
        const RenderContext& context) = 0;

protected:
    Visual2DRenderSystem() = default;

private:
    // In the interface, so every implementation lends itself; checked after the implementation's members are gone.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

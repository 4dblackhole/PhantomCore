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


namespace PhantomCore
{
// Pixel images alive at once in one renderer; their texture slots are reused after release.
inline constexpr std::size_t MaxPixelImages = 128;

class Visual2DRenderSystem
{
public:
    virtual ~Visual2DRenderSystem() = default;

    Visual2DRenderSystem(const Visual2DRenderSystem&) = delete;
    Visual2DRenderSystem& operator=(const Visual2DRenderSystem&) = delete;

    // Loads a PNG/WIC-supported image once and returns an opaque handle
    // that can be assigned to a SpriteVisualComponent or widget style.
    // The same path returns the same handle until ReleaseImage releases it.
    // A file that is missing or does not decode is expected (user content): the decoder's reason is returned
    // and nothing is loaded or used up. A failing device or WIC itself still throws.
    [[nodiscard]] virtual std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path) = 0;
    // The same, read just large enough to cover fit's screen pixels (ImageFitStep, ImageFitExtent); its mip levels
    // draw it smaller. A live image of the path that covers the step lends its texture instead of reading again
    // (ImageStepCovers); the step still gets its own handle, released on its own. The same path and step returns
    // the same handle, like the path form.
    // A backend that cannot read smaller (a test fake) loads the file's size.
    [[nodiscard]] virtual std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path, ImageFit)
    {
        return LoadImageFile(path);
    }
    // Start/poll CPU decoding without waiting: pending, ready (the images can then be registered on the render
    // thread) or why one of them failed. A request is prepared at its fit's step and taken by LoadImageFile of
    // the same path and fit; the path form prepares each file at its size.
    [[nodiscard]] virtual ImagePreparationStatus PrepareImages(std::span<const ImageRequest>)
    {
        return ImagePreparation::Ready;
    }
    [[nodiscard]] virtual ImagePreparationStatus PrepareImages(std::span<const std::filesystem::path>)
    {
        return ImagePreparation::Ready;
    }
    // Drops prepared images nobody registered, for example when the Scene that asked for them ends. Each request
    // gets its own failures, so a broken image of one Scene never reaches the next one. A request drops its own
    // step; a path drops every step of that file.
    virtual void ReleasePreparedImages(std::span<const ImageRequest>)
    {
    }
    virtual void ReleasePreparedImages(std::span<const std::filesystem::path>)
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
    // Frames already submitted keep sampling it, so its slot is reused only after the frame ring
    // has passed them (a pixel slot by a pixel image, a file slot by the next file load). Packets
    // that still name it after release draw nothing. A released file path loads again as a new handle.
    virtual void ReleaseImage(ImageHandle) noexcept
    {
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
};

} // namespace PhantomCore

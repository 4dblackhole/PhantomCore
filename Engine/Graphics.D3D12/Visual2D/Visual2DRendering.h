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

    // Registers a PNG/WIC-supported image file and returns an opaque handle that can be assigned to a
    // SpriteVisualComponent or widget style. Only the file's header is read here: the handle and its size
    // (GetImageSize) are there at once, the pixels are decoded on a worker thread and uploaded a few images a frame,
    // and until then the image draws nothing (ImageStatus says how far it is). An image that is live or kept
    // (ReleaseImage) draws from the first frame. The file is read just large enough to cover fit's screen pixels
    // (ImageFitStep, ImageFitExtent; {} keeps the file's size); its mip levels draw it smaller. The same path and
    // step returns the same handle until ReleaseImage releases it. A live image of the path that covers the step
    // lends its texture instead of reading again (ImageStepCovers); the step still gets its own handle, released on
    // its own. A texture that is there (a live or a kept image) is taken before a read still on its way, and an
    // image whose read failed lends nothing: the step reads the file itself.
    // A file that is missing or whose header does not read, or an empty path, is expected (user content): the reason
    // is returned and nothing is loaded or used up. A file that fails only while it is decoded keeps its handle and
    // fails later (ImageStatus). A failing device or WIC itself still throws.
    [[nodiscard]] virtual std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path, ImageFit fit) = 0;
    // The file at its own size.
    [[nodiscard]] std::variant<ImageHandle, std::string> LoadImageFile(const std::filesystem::path& path)
    {
        return LoadImageFile(path, ImageFit{});
    }
    // The same for a file that has a stand-in (a skin's image and the built-in one of its name). When path cannot be
    // opened, fallback is loaded in its place and its handle returned; when path fails only while it is decoded, the
    // handle shows fallback's picture (its size is then fallback's, once read) and is not kept after release. The
    // reason is path's own when neither loads.
    // An empty fallback is none. The fallback belongs to the read: a request that finds the path's image already
    // there or on its way shares it as it is, whatever fallback it names. A backend that reads at once (a test fake)
    // needs only the form above: this tries one file after the other.
    [[nodiscard]] virtual std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path, const ImageFit fit, const std::filesystem::path& fallback)
    {
        std::variant<ImageHandle, std::string> loaded = LoadImageFile(path, fit);
        if (std::holds_alternative<ImageHandle>(loaded) || fallback.empty())
            return loaded;
        std::variant<ImageHandle, std::string> replaced = LoadImageFile(fallback, fit);
        return std::holds_alternative<ImageHandle>(replaced) ? replaced : loaded;
    }
    // How far an image is. A caller that must not show a screen before its images are there (a loading screen), or
    // that swaps a picture only when the next one can be drawn, polls this; everything else just draws. A pixel
    // image is ready when it is made. A handle this renderer does not have gives a reason. A backend that reads at
    // once is always ready.
    [[nodiscard]] virtual ImagePreparationStatus ImageStatus(ImageHandle) const
    {
        return ImagePreparation::Ready;
    }
    // Waits until every image still being read is decoded and uploads them all, whatever a frame's share is. For
    // tools and tests that need a complete frame now (a video frame, a pixel check); a game polls ImageStatus behind
    // a loading screen instead. Call on the engine thread.
    virtual void FinishImageLoads()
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
    // (see ReleaseImage) there is no room: the reason is returned and nothing is made, and so is
    // an empty size, a side longer than 16384 or a wrong byte count. A backend without textures
    // (a test fake) returns an empty handle; draw nothing or fall back on that.
    [[nodiscard]] virtual std::variant<ImageHandle, std::string> CreatePixelImage(
        std::uint32_t, std::uint32_t, std::span<const std::uint8_t>)
    {
        return ImageHandle{};
    }
    // Draws canvas once into an image of its own, width x height target pixels, for a picture made of many parts that
    // seldom changes: a graph of thousands of rectangles is then one image to draw. The Canvas is read now and can go
    // at once; the picture is drawn with the next frame, before anything that shows it. A changed picture is a new
    // image. The Canvas's logical size covers the whole image. Its own images must be ready (ImageStatus): one that is
    // still being read is missing from the picture for good.
    // The picture starts transparent and lies on whatever is below it as the Canvas itself would.
    // Call on the engine thread. It lives until ReleaseImage or renderer shutdown; its texture goes once the GPU has
    // finished the frames that show it. The reason is returned and nothing is made for an empty size, a side longer
    // than 16384, or while the texture heap has no descriptor for it (TextureManager::CreateRenderTargetTexture). A
    // backend without textures (a test fake) returns an empty handle; draw the parts themselves then.
    [[nodiscard]] virtual std::variant<ImageHandle, std::string> CreateCanvasImage(
        const Visual2DCanvas&, std::uint32_t, std::uint32_t)
    {
        return ImageHandle{};
    }
    // Releases an image made by CreatePixelImage, CreateCanvasImage or LoadImageFile; unknown handles are ignored. An image still being
    // read is not read any further.
    // Frames already submitted keep sampling it, so its slot is reused only after the GPU has finished
    // them and the frame being recorded (a pixel slot by a pixel image, a file slot by the next file load). Packets
    // that still name it after release draw nothing. A released file path loads again as a new handle.
    // Within the limits of EngineConfig::releasedImages the texture of a released file image is kept: loading the
    // path again takes it without reading the file, unless the file changed or is gone (ImageFileStamp). Only a
    // texture that shows its own file is kept: not one released before it was read, nor a fallback's picture.
    virtual void ReleaseImage(ImageHandle) noexcept
    {
    }
    // What is kept now. A backend that keeps nothing reports zeros.
    [[nodiscard]] virtual ReleasedImageStatistics ReleasedImages() const noexcept
    {
        return {};
    }
    // Image packets drawn so far that named a handle this renderer does not have: released, or never made. Each is a
    // lifetime bug in the caller (a sprite outlived the lease of its image), so tests expect 0. An image that is
    // still being read, or was not read, is known and not counted. A backend without textures counts nothing.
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
    // The Canvas is drawn into a render target the renderer keeps for the plane. While the texture heap has no
    // descriptor for that target (TextureManager::CreateRenderTargetTexture) this plane is not drawn and the others
    // are: every frame tries again, and the run's record gets one line while that lasts. A development build
    // (Debug, QA) draws a "NO SLOT" texture on the plane meanwhile.
    virtual void SubmitPlane(
        const Visual2DCanvas& canvas,
        const RenderContext& context,
        const Float4x4& surfaceWorld,
        Size surfaceWorldSize,
        const Float4x4& viewProjection) = 0;

    // A render target for RenderToTexture, or the reason there is none while the texture heap has no descriptor for
    // it (TextureManager::CreateRenderTargetTexture). Nothing is made then, and a later call can succeed.
    [[nodiscard]] virtual std::variant<RenderTargetTextureHandle, std::string> CreateCanvasRenderTarget(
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

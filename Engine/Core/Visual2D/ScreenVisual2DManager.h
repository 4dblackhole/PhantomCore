#pragma once

#include "Visual2D/Visual2DCanvas.h"
#include "Rendering/ImageFit.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>


namespace PhantomCore
{
struct RenderContext;
class Visual2DRenderSystem;



using ScreenCanvasId = std::uint64_t;
inline constexpr ScreenCanvasId InvalidScreenCanvasId = 0;

class ScreenVisual2DManager;

struct ScreenCanvasSettings
{
    Size referenceSize{1280.0F, 720.0F};
    CanvasScaleMode scaleMode{CanvasScaleMode::FixedHeight};
    Point screenOrigin{};
    std::uint32_t zOrder{};
    bool visible{};
};

// Move-only ownership token for a Canvas stored by
// ScreenVisual2DManager. Resetting or destroying the token removes the
// Canvas, so Scene cleanup cannot accidentally leave it registered.
// The token must not outlive its manager.
class ScreenCanvasHandle final
{
public:
    ScreenCanvasHandle() = default;
    ~ScreenCanvasHandle();
    ScreenCanvasHandle(const ScreenCanvasHandle&) = delete;
    ScreenCanvasHandle& operator=(const ScreenCanvasHandle&) = delete;
    ScreenCanvasHandle(ScreenCanvasHandle&& other) noexcept;
    ScreenCanvasHandle& operator=(ScreenCanvasHandle&& other) noexcept;

    [[nodiscard]] Visual2DCanvas* Get() noexcept;
    [[nodiscard]] const Visual2DCanvas* Get() const noexcept;
    [[nodiscard]] ScreenCanvasId Id() const noexcept;
    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] bool SetVisible(bool visible) noexcept;
    [[nodiscard]] bool SetPlacement(
        Point screenOrigin,
        std::uint32_t zOrder) noexcept;
    void Reset() noexcept;

private:
    friend class ScreenVisual2DManager;
    ScreenCanvasHandle(
        ScreenVisual2DManager& manager,
        ScreenCanvasId id) noexcept;

    ScreenVisual2DManager* manager_{};
    ScreenCanvasId id_{InvalidScreenCanvasId};
};

// Owns game-wide screen Canvas trees and their image registrations.
// SceneGameClient drives this service, so Scenes only mutate presentation
// state and never submit a Canvas through a render backend themselves.
class ScreenVisual2DManager final
{
public:
    ScreenVisual2DManager() = default;
    ~ScreenVisual2DManager();
    ScreenVisual2DManager(const ScreenVisual2DManager&) = delete;
    ScreenVisual2DManager& operator=(const ScreenVisual2DManager&) = delete;

    void Initialize(
        Visual2DRenderSystem& rendering,
        Size viewportSize);
    void Shutdown() noexcept;

    [[nodiscard]] ScreenCanvasId CreateCanvas(
        const ScreenCanvasSettings& settings = {});
    [[nodiscard]] ScreenCanvasHandle CreateOwnedCanvas(
        const ScreenCanvasSettings& settings = {});
    [[nodiscard]] Visual2DCanvas* FindCanvas(ScreenCanvasId id) noexcept;
    [[nodiscard]] const Visual2DCanvas* FindCanvas(
        ScreenCanvasId id) const noexcept;
    [[nodiscard]] bool RemoveCanvas(ScreenCanvasId id) noexcept;
    [[nodiscard]] bool SetCanvasVisible(
        ScreenCanvasId id,
        bool visible) noexcept;
    [[nodiscard]] bool SetCanvasPlacement(
        ScreenCanvasId id,
        Point screenOrigin,
        std::uint32_t zOrder) noexcept;

    // Paths are cached until ReleaseImage or the end of this Client lifetime: every RegisterImage of
    // one path returns the same handle. The backend still owns the GPU texture while this manager owns
    // the game-facing registry. A file that is missing or does not decode is expected for user content:
    // TryRegisterImage returns the decoder's reason and registers nothing, so the caller can show a fallback.
    // RegisterImage throws that reason as std::runtime_error, for files that must exist (a built-in skin's);
    // for files that may be absent, use TryRegisterImage, or ask Visual2DRenderSystem::PrepareImages first
    // and AliasImage a fallback for a path that failed.
    // A fit reads the file just large enough to cover its screen pixels (Visual2DRenderSystem::LoadImageFile);
    // each path and fit step is cached apart, and a live image of the path that covers the step may be returned.
    [[nodiscard]] std::variant<ImageHandle, std::string> TryRegisterImage(const std::filesystem::path& path,
                                                                          ImageFit fit = {});
    [[nodiscard]] ImageHandle RegisterImage(const std::filesystem::path& path, ImageFit fit = {});
    // Makes RegisterImage(path) return an image this manager already has, for every fit, for example a fallback
    // for a file that does not decode, without opening the file. The path keeps it until ReleaseImage of that
    // image. A path that is already registered (at any fit) or aliased keeps its own image and false is returned.
    bool AliasImage(const std::filesystem::path& path, ImageHandle image);
    // Empty for an image this manager's renderer does not have.
    [[nodiscard]] std::optional<Size> GetImageSize(ImageHandle image) const noexcept;
    // Pixel images through the renderer (see Visual2DRenderSystem::CreatePixelImage).
    [[nodiscard]] std::variant<ImageHandle, std::string> CreatePixelImage(std::uint32_t width, std::uint32_t height,
                                                                          std::span<const std::uint8_t> rgba8);
    // Releases a pixel image or a registered file image (see Visual2DRenderSystem::ReleaseImage). A file
    // image is shared by every holder of its handle, so release it only when none of them draws it any
    // more; its path then registers again as a new image.
    void ReleaseImage(ImageHandle image) noexcept;

    void Update(double elapsedSeconds);
    void Render(const RenderContext& context);
    void OnResize(std::uint32_t width, std::uint32_t height);
    [[nodiscard]] std::size_t CanvasCount() const noexcept;
    [[nodiscard]] std::size_t ImageCount() const noexcept;

private:
    // Built in place in canvases_, whose map node keeps the Canvas address stable for FindCanvas.
    struct ScreenCanvas
    {
        ScreenCanvas(NodeIdSource& nodeIds, const ScreenCanvasSettings& settings, Size viewportSize);

        Visual2DCanvas canvas;
        Point screenOrigin{};
        std::uint32_t zOrder{};
        bool visible{};
    };

    // The renderer's Visual2D system, borrowed from Run's EngineServices. Run keeps the renderer alive until
    // after the Client's Shutdown, and Shutdown clears this.
    Visual2DRenderSystem* rendering_{};
    Size viewportSize_{};
    // One id scope for every canvas of this manager, lent to each; declared before canvases_, so it outlives
    // their nodes.
    NodeIdSource nodeIds_;
    std::map<ScreenCanvasId, ScreenCanvas> canvases_;
    // Whether the path's key (ImageCacheKey(path)) is registered at any fit step.
    [[nodiscard]] bool IsRegistered(std::wstring_view pathKey) const;

    // Registered images by path and fit step (ImageCacheKey(path, step)); aliases by path alone, checked first.
    std::map<std::wstring, ImageHandle, std::less<>> images_;
    std::map<std::wstring, ImageHandle, std::less<>> aliases_;
    ScreenCanvasId nextCanvasId_{1};
};

} // namespace PhantomCore

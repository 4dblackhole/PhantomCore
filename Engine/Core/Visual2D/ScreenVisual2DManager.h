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

// Move-only ownership of one image for ScreenVisual2DManager: each lease of an image counts once, and the image is
// released when its last lease ends. Sprites take the handle (Get) as a borrowed value, so the owner of a lease keeps
// it until no node draws the image any more (declare the lease before the Canvas handle whose nodes draw it). A lease
// must not outlive its manager; leases ended after the manager's Shutdown (also after it is initialized again) do
// nothing. Leases are made, moved and ended on the thread that drives the manager (the Scene thread).
class ImageLease final
{
public:
    ImageLease() = default;
    ~ImageLease();

    ImageLease(const ImageLease&) = delete;
    ImageLease& operator=(const ImageLease&) = delete;
    ImageLease(ImageLease&& other) noexcept;
    ImageLease& operator=(ImageLease&& other) noexcept;

    // The leased image, to set on sprites; empty for an empty lease.
    [[nodiscard]] ImageHandle Get() const noexcept { return image_; }
    // Whether this holds a lease; a held lease's image is never empty.
    [[nodiscard]] explicit operator bool() const noexcept { return manager_ != nullptr; }
    // Ends this lease (the image is released if it was the last one); the lease is empty after.
    void Reset() noexcept;

private:
    friend class ScreenVisual2DManager;
    ImageLease(ScreenVisual2DManager& manager, ImageHandle image, std::uint64_t generation) noexcept;

    ScreenVisual2DManager* manager_{}; // style-allow(raw-pointer-member): the manager that counts this lease, borrowed like ScreenCanvasHandle.
    ImageHandle image_{};
    // The manager's run the lease was made in; a lease of an earlier run ends without touching the current one.
    std::uint64_t generation_{};
};

// Move-only ownership of a path alias (ScreenVisual2DManager::LeaseAlias): while it lives the path registers as its
// target image, which it keeps leased. Ending it forgets the alias, so the path opens its own file again. Empty when
// the alias was refused. The same thread and lifetime rules as ImageLease apply.
class ImageAliasLease final
{
public:
    ImageAliasLease() = default;
    ~ImageAliasLease();

    ImageAliasLease(const ImageAliasLease&) = delete;
    ImageAliasLease& operator=(const ImageAliasLease&) = delete;
    ImageAliasLease(ImageAliasLease&& other) noexcept;
    ImageAliasLease& operator=(ImageAliasLease&& other) noexcept;

    // Whether this holds an alias.
    [[nodiscard]] explicit operator bool() const noexcept { return manager_ != nullptr; }
    void Reset() noexcept;

private:
    friend class ScreenVisual2DManager;
    ImageAliasLease(ScreenVisual2DManager& manager, std::wstring pathKey, ImageHandle target,
                    std::uint64_t generation) noexcept;

    ScreenVisual2DManager* manager_{}; // style-allow(raw-pointer-member): the manager that counts this lease, borrowed like ScreenCanvasHandle.
    std::wstring pathKey_;
    ImageHandle target_{};
    std::uint64_t generation_{};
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

    // Leased images (ImageLease). A path and fit step is one image: every lease of it gets the same handle and
    // counts once, and the last lease to end releases it. A live image of the path that covers the step may lend
    // its picture (Visual2DRenderSystem::LoadImageFile). A file that is missing or does not decode returns the
    // decoder's reason and leases nothing; LeaseImage throws it, for built-in files that must exist. A path that
    // registers as no image (a frozen alias to an empty handle) gives an empty lease, which counts nothing.
    [[nodiscard]] std::variant<ImageLease, std::string> TryLeaseImage(const std::filesystem::path& path,
                                                                      ImageFit fit = {});
    [[nodiscard]] ImageLease LeaseImage(const std::filesystem::path& path, ImageFit fit = {});
    // A pixel image (see Visual2DRenderSystem::CreatePixelImage) owned by the returned lease. A backend without
    // textures returns an empty lease.
    [[nodiscard]] std::variant<ImageLease, std::string> LeasePixelImage(std::uint32_t width, std::uint32_t height,
                                                                        std::span<const std::uint8_t> rgba8);
    // Makes the path register as target's image at every fit (a fallback for a file that does not decode) while the
    // returned lease lives; target stays leased by it. Empty when the path is already registered or aliased (it keeps
    // its own image) or target is not a live lease of this manager.
    [[nodiscard]] ImageAliasLease LeaseAlias(const std::filesystem::path& path, const ImageLease& target);
    // Live leases of an image (0 for one that is not leased) and of all images, for diagnostics and tests.
    [[nodiscard]] std::size_t LeaseCount(ImageHandle image) const noexcept;
    [[nodiscard]] std::size_t LiveLeases() const noexcept;
    // Leases still live when Shutdown last ran: their owners outlived the run (a lifetime bug the caller can report).
    [[nodiscard]] std::size_t LeasesLeftAtShutdown() const noexcept { return leasesLeftAtShutdown_; }

    // Frozen registration API, kept until every caller holds leases. A registered image is pinned: its leases ending
    // do not release it, only ReleaseImage or the end of this Client lifetime.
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
    // image, which this pins: leases of the path never release it. A path that is already registered (at any fit)
    // or aliased keeps its own image and false is returned.
    bool AliasImage(const std::filesystem::path& path, ImageHandle image);
    // Empty for an image this manager's renderer does not have.
    [[nodiscard]] std::optional<Size> GetImageSize(ImageHandle image) const noexcept;
    // Pixel images through the renderer (see Visual2DRenderSystem::CreatePixelImage).
    [[nodiscard]] std::variant<ImageHandle, std::string> CreatePixelImage(std::uint32_t width, std::uint32_t height,
                                                                          std::span<const std::uint8_t> rgba8);
    // Releases a pixel image or a registered file image (see Visual2DRenderSystem::ReleaseImage) at once, whoever
    // leases it (their leases then do nothing). A file image is shared by every holder of its handle, so release it
    // only when none of them draws it any more; its path then registers again as a new image. Frozen: leases release
    // their own images.
    void ReleaseImage(ImageHandle image) noexcept;

    void Update(double elapsedSeconds);
    void Render(const RenderContext& context);
    void OnResize(std::uint32_t width, std::uint32_t height);
    [[nodiscard]] std::size_t CanvasCount() const noexcept;
    [[nodiscard]] std::size_t ImageCount() const noexcept;

private:
    friend class ImageLease;
    friend class ImageAliasLease;
    // How an image is held: by leases, and pinned by the frozen RegisterImage.
    struct ImageUse
    {
        std::size_t leases{};
        bool pinned{};
    };
    // A lease of a registered image; an empty one for an empty handle.
    [[nodiscard]] ImageLease AddLease(ImageHandle image);
    [[nodiscard]] bool Owns(const ImageLease& lease) const noexcept;
    void EndLease(ImageHandle image, std::uint64_t generation) noexcept;
    void EndAlias(std::wstring_view pathKey, ImageHandle target, std::uint64_t generation) noexcept;
    // Forgets every key of the image and releases it in the renderer.
    void Forget(ImageHandle image) noexcept;
    // The image a registration of path and fit finds or loads, before it is leased or pinned.
    [[nodiscard]] std::variant<ImageHandle, std::string> FindOrLoad(const std::filesystem::path& path, ImageFit fit,
                                                                    bool& aliased);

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
    // Leased or pinned images by handle value; an image in neither (a frozen pixel image) is released only by
    // ReleaseImage.
    std::map<std::uint64_t, ImageUse> uses_;
    // Counts the runs (Shutdown starts a new one): a renderer may hand out the same handle values again after it.
    std::uint64_t generation_{1};
    std::size_t leasesLeftAtShutdown_{};
    ScreenCanvasId nextCanvasId_{1};
};

} // namespace PhantomCore

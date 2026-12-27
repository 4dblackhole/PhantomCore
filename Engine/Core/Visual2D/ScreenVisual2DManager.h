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

    // The manager that owns the canvas; a handle must not outlive it (checked builds stop when one does).
    Borrowed<ScreenVisual2DManager> manager_;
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
    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(manager_); }
    // Ends this lease (the image is released if it was the last one); the lease is empty after.
    void Reset() noexcept;

private:
    friend class ScreenVisual2DManager;
    ImageLease(ScreenVisual2DManager& manager, ImageHandle image, std::uint64_t generation) noexcept;

    // The manager that counts this lease, borrowed like ScreenCanvasHandle.
    Borrowed<ScreenVisual2DManager> manager_;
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
    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(manager_); }
    void Reset() noexcept;

private:
    friend class ScreenVisual2DManager;
    ImageAliasLease(ScreenVisual2DManager& manager, std::wstring pathKey, ImageHandle target,
                    std::uint64_t generation) noexcept;

    // The manager that counts this lease, borrowed like ScreenCanvasHandle.
    Borrowed<ScreenVisual2DManager> manager_;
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
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    void Initialize(
        Visual2DRenderSystem& rendering,
        Size viewportSize);
    // Canvases of its own over the image registry of `images`: every lease and alias made here is one of that manager,
    // so an image two screens share is released when the last of both lets go. For a second set of screens beside the
    // window's (frames drawn off screen). `images` is initialized and outlives this run.
    void Initialize(ScreenVisual2DManager& images, Size viewportSize);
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
    // counts once, and the last lease to end releases it (its path then reads the file again). A fit reads the file
    // just large enough to cover its screen pixels, and a live image of the path that covers the step may lend its
    // picture (Visual2DRenderSystem::LoadImageFile). The backend owns the GPU texture; this manager owns the
    // game-facing registry. The lease and the image's size are there at once; the renderer reads the pixels on its
    // worker, and the image draws nothing until they are uploaded (GetImageStatus). A file that is missing or cannot
    // be opened is expected for user content: TryLeaseImage returns the decoder's reason and leases nothing, so the
    // caller can show something else. For a built-in file that must exist, the caller decides what its failure means
    // (a damaged installation, a bug).
    // fallback is a file shown in path's place when path cannot be read (a skin's image and the built-in one of
    // its name; empty for none): the lease is then of fallback's picture, also when path fails only on the worker.
    [[nodiscard]] std::variant<ImageLease, std::string> TryLeaseImage(const std::filesystem::path& path,
                                                                      ImageFit fit = {},
                                                                      const std::filesystem::path& fallback = {});
    // One more lease of the image path and fit are registered as (or aliased to); empty when nothing is. It reads
    // no file, so a caller whose fallback costs something to find asks this first.
    [[nodiscard]] ImageLease LeaseRegistered(const std::filesystem::path& path, ImageFit fit = {});
    // A pixel image (see Visual2DRenderSystem::CreatePixelImage) owned by the returned lease. A backend without
    // textures returns an empty lease.
    [[nodiscard]] std::variant<ImageLease, std::string> LeasePixelImage(std::uint32_t width, std::uint32_t height,
                                                                        std::span<const std::uint8_t> rgba8);
    // A Canvas drawn once into an image (see Visual2DRenderSystem::CreateCanvasImage) owned by the returned lease: the
    // last lease that ends releases the picture. A backend without textures returns an empty lease.
    [[nodiscard]] std::variant<ImageLease, std::string> LeaseCanvasImage(const Visual2DCanvas& canvas,
                                                                         std::uint32_t width, std::uint32_t height);
    // Makes the path register as target's image at every fit (a fallback for a file that does not decode) while the
    // returned lease lives; target stays leased by it. Empty when the path is already registered or aliased (it keeps
    // its own image) or target is not a live lease of this manager.
    [[nodiscard]] ImageAliasLease LeaseAlias(const std::filesystem::path& path, const ImageLease& target);
    // Live leases of an image (0 for one that is not leased) and of all images, for diagnostics and tests.
    [[nodiscard]] std::size_t LeaseCount(ImageHandle image) const noexcept;
    [[nodiscard]] std::size_t LiveLeases() const noexcept;
    // Leases still live when the last run's Shutdown ran: their owners outlived the run (a lifetime bug the caller
    // can report). A Shutdown of a manager that is not running (the destructor's) keeps it.
    [[nodiscard]] std::size_t LeasesLeftAtShutdown() const noexcept { return leasesLeftAtShutdown_; }
    // Empty for an image this manager's renderer does not have.
    [[nodiscard]] std::optional<Size> GetImageSize(ImageHandle image) const noexcept;
    // How far the image is, or why it was not read (Visual2DRenderSystem::ImageStatus).
    [[nodiscard]] ImagePreparationStatus GetImageStatus(ImageHandle image) const;

    void Update(double elapsedSeconds);
    void Render(const RenderContext& context);
    void OnResize(std::uint32_t width, std::uint32_t height);
    [[nodiscard]] std::size_t CanvasCount() const noexcept;
    [[nodiscard]] std::size_t ImageCount() const noexcept;

private:
    friend class ImageLease;
    friend class ImageAliasLease;
    // A lease of a registered image; an empty one for an empty handle.
    [[nodiscard]] ImageLease AddLease(ImageHandle image);
    [[nodiscard]] bool Owns(const ImageLease& lease) const noexcept;
    void EndLease(ImageHandle image, std::uint64_t generation) noexcept;
    void EndAlias(std::wstring_view pathKey, ImageHandle target, std::uint64_t generation) noexcept;
    // Forgets every key of the image and releases it in the renderer.
    void Forget(ImageHandle image) noexcept;
    // The image path and fit are registered as or aliased to; empty when nothing is.
    [[nodiscard]] ImageHandle FindRegistered(const std::filesystem::path& normalized, ImageFit fit) const;
    // The image a lease of path and fit finds or loads, before it is counted.
    [[nodiscard]] std::variant<ImageHandle, std::string> FindOrLoad(const std::filesystem::path& path, ImageFit fit,
                                                                    const std::filesystem::path& fallback);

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
    Borrowed<Visual2DRenderSystem> rendering_;
    // The manager whose registry this one uses (Initialize); null for one with its own.
    Borrowed<ScreenVisual2DManager> sharedImages_;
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
    // Live leases by image handle value; an image leaves with its last lease.
    std::map<std::uint64_t, std::size_t> leases_;
    // Counts the runs (Shutdown starts a new one): a renderer may hand out the same handle values again after it.
    std::uint64_t generation_{1};
    std::size_t leasesLeftAtShutdown_{};
    ScreenCanvasId nextCanvasId_{1};
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

#include "Visual2D/ScreenVisual2DManager.h"
#include "Visual2D/ImageCacheKey.h"

#include "Visual2D/Visual2DRendering.h"
#include "Contract/ContractFailure.h"

#include <algorithm>
#include <cassert>
#include <cwctype>
#include <utility>


namespace PhantomCore
{
ScreenCanvasHandle::ScreenCanvasHandle(
    ScreenVisual2DManager& manager,
    const ScreenCanvasId id) noexcept
    : manager_(manager), id_(id)
{
}

ScreenCanvasHandle::~ScreenCanvasHandle()
{
    Reset();
}

ScreenCanvasHandle::ScreenCanvasHandle(
    ScreenCanvasHandle&& other) noexcept
    : manager_(std::exchange(other.manager_, {})),
      id_(std::exchange(other.id_, InvalidScreenCanvasId))
{
}

ScreenCanvasHandle& ScreenCanvasHandle::operator=(
    ScreenCanvasHandle&& other) noexcept
{
    if (this != &other)
    {
        Reset();
        manager_ = std::exchange(other.manager_, {});
        id_ = std::exchange(other.id_, InvalidScreenCanvasId);
    }
    return *this;
}

Visual2DCanvas* ScreenCanvasHandle::Get() noexcept
{
    return manager_ == nullptr ? nullptr : manager_->FindCanvas(id_);
}

const Visual2DCanvas* ScreenCanvasHandle::Get() const noexcept
{
    return manager_ == nullptr ? nullptr : manager_->FindCanvas(id_);
}

ScreenCanvasId ScreenCanvasHandle::Id() const noexcept
{
    return id_;
}

ScreenCanvasHandle::operator bool() const noexcept
{
    return Get() != nullptr;
}

bool ScreenCanvasHandle::SetVisible(const bool visible) noexcept
{
    return manager_ != nullptr &&
        manager_->SetCanvasVisible(id_, visible);
}

bool ScreenCanvasHandle::SetPlacement(
    const Point screenOrigin,
    const std::uint32_t zOrder) noexcept
{
    return manager_ != nullptr &&
        manager_->SetCanvasPlacement(id_, screenOrigin, zOrder);
}

void ScreenCanvasHandle::Reset() noexcept
{
    if (manager_ != nullptr)
    {
        static_cast<void>(manager_->RemoveCanvas(id_));
    }
    manager_.Reset();
    id_ = InvalidScreenCanvasId;
}

ImageLease::ImageLease(ScreenVisual2DManager& manager, const ImageHandle image, const std::uint64_t generation) noexcept
    : manager_(manager), image_(image), generation_(generation)
{
}

ImageLease::~ImageLease()
{
    Reset();
}

ImageLease::ImageLease(ImageLease&& other) noexcept
    : manager_(std::exchange(other.manager_, {})), image_(std::exchange(other.image_, {})),
      generation_(std::exchange(other.generation_, 0))
{
}

ImageLease& ImageLease::operator=(ImageLease&& other) noexcept
{
    if (this != &other)
    {
        Reset();
        manager_ = std::exchange(other.manager_, {});
        image_ = std::exchange(other.image_, {});
        generation_ = std::exchange(other.generation_, 0);
    }
    return *this;
}

void ImageLease::Reset() noexcept
{
    if (manager_ != nullptr)
        manager_->EndLease(image_, generation_);
    manager_.Reset();
    image_ = {};
    generation_ = 0;
}

ImageAliasLease::ImageAliasLease(ScreenVisual2DManager& manager, std::wstring pathKey, const ImageHandle target,
                                 const std::uint64_t generation) noexcept
    : manager_(manager), pathKey_(std::move(pathKey)), target_(target), generation_(generation)
{
}

ImageAliasLease::~ImageAliasLease()
{
    Reset();
}

ImageAliasLease::ImageAliasLease(ImageAliasLease&& other) noexcept
    : manager_(std::exchange(other.manager_, {})), pathKey_(std::move(other.pathKey_)),
      target_(std::exchange(other.target_, {})), generation_(std::exchange(other.generation_, 0))
{
    other.pathKey_.clear();
}

ImageAliasLease& ImageAliasLease::operator=(ImageAliasLease&& other) noexcept
{
    if (this != &other)
    {
        Reset();
        manager_ = std::exchange(other.manager_, {});
        pathKey_ = std::move(other.pathKey_);
        other.pathKey_.clear();
        target_ = std::exchange(other.target_, {});
        generation_ = std::exchange(other.generation_, 0);
    }
    return *this;
}

void ImageAliasLease::Reset() noexcept
{
    if (manager_ != nullptr)
        manager_->EndAlias(pathKey_, target_, generation_);
    manager_.Reset();
    pathKey_.clear();
    target_ = {};
    generation_ = 0;
}

ScreenVisual2DManager::ScreenCanvas::ScreenCanvas(
    NodeIdSource& nodeIds,
    const ScreenCanvasSettings& settings,
    const Size viewportSize)
    : canvas(nodeIds, settings.referenceSize, settings.scaleMode),
      screenOrigin(settings.screenOrigin),
      zOrder(settings.zOrder),
      visible(settings.visible)
{
    // Throwing here leaves no entry in canvases_.
    canvas.SetViewportSize(viewportSize);
}

ScreenVisual2DManager::~ScreenVisual2DManager()
{
    Shutdown();
}

void ScreenVisual2DManager::Initialize(
    Visual2DRenderSystem& rendering,
    const Size viewportSize)
{
    if (rendering_ != nullptr)
    {
        FailContract(
            "ScreenVisual2DManager is already initialized.");
    }
    rendering_ = Borrowed<Visual2DRenderSystem>(rendering);
    viewportSize_ = viewportSize;
}

void ScreenVisual2DManager::Initialize(ScreenVisual2DManager& images, const Size viewportSize)
{
    if (images.rendering_ == nullptr || &images == this)
        FailContract("A shared image registry must belong to another initialized ScreenVisual2DManager.");
    Initialize(*images.rendering_, viewportSize);
    sharedImages_ = Borrowed<ScreenVisual2DManager>(images);
}

void ScreenVisual2DManager::Shutdown() noexcept
{
    // A second Shutdown (the destructor's) keeps the last run's report.
    if (rendering_ == nullptr)
        return;
    canvases_.clear();
    images_.clear();
    aliases_.clear();
    leasesLeftAtShutdown_ = LiveLeases();
    // Leases ended after this belong to an earlier run and do nothing, even when the renderer hands out their handle
    // values again.
    leases_.clear();
    ++generation_;
    sharedImages_.Reset();
    rendering_.Reset();
    viewportSize_ = {};
}

ScreenCanvasId ScreenVisual2DManager::CreateCanvas(
    const ScreenCanvasSettings& settings)
{
    if (rendering_ == nullptr)
    {
        FailContract(
            "ScreenVisual2DManager must be initialized before use.");
    }
    if (nextCanvasId_ == InvalidScreenCanvasId)
    {
        FailContract("Screen Canvas IDs are exhausted.");
    }

    const ScreenCanvasId id = nextCanvasId_++;
    canvases_.try_emplace(id, nodeIds_, settings, viewportSize_);
    return id;
}

ScreenCanvasHandle ScreenVisual2DManager::CreateOwnedCanvas(
    const ScreenCanvasSettings& settings)
{
    return ScreenCanvasHandle(*this, CreateCanvas(settings));
}

Visual2DCanvas* ScreenVisual2DManager::FindCanvas(
    const ScreenCanvasId id) noexcept
{
    const auto canvas = canvases_.find(id);
    return canvas == canvases_.end() ? nullptr : &canvas->second.canvas;
}

const Visual2DCanvas* ScreenVisual2DManager::FindCanvas(
    const ScreenCanvasId id) const noexcept
{
    const auto canvas = canvases_.find(id);
    return canvas == canvases_.end() ? nullptr : &canvas->second.canvas;
}

bool ScreenVisual2DManager::RemoveCanvas(const ScreenCanvasId id) noexcept
{
    return canvases_.erase(id) != 0;
}

bool ScreenVisual2DManager::SetCanvasVisible(
    const ScreenCanvasId id,
    const bool visible) noexcept
{
    const auto canvas = canvases_.find(id);
    if (canvas == canvases_.end())
    {
        return false;
    }
    canvas->second.visible = visible;
    return true;
}

bool ScreenVisual2DManager::SetCanvasPlacement(
    const ScreenCanvasId id,
    const Point screenOrigin,
    const std::uint32_t zOrder) noexcept
{
    const auto canvas = canvases_.find(id);
    if (canvas == canvases_.end())
    {
        return false;
    }
    canvas->second.screenOrigin = screenOrigin;
    canvas->second.zOrder = zOrder;
    return true;
}

ImageHandle ScreenVisual2DManager::FindRegistered(const std::filesystem::path& normalized, const ImageFit fit) const
{
    // An aliased path answers every fit with its alias and is never opened.
    if (const auto alias = aliases_.find(Visual2DDetail::ImageCacheKey(normalized)); alias != aliases_.end())
        return alias->second;
    const auto cached = images_.find(Visual2DDetail::ImageCacheKey(normalized, ImageFitStep(fit)));
    return cached == images_.end() ? ImageHandle{} : cached->second;
}

std::variant<ImageHandle, std::string> ScreenVisual2DManager::FindOrLoad(const std::filesystem::path& path,
                                                                         const ImageFit fit,
                                                                         const std::filesystem::path& fallback)
{
    if (rendering_ == nullptr)
    {
        FailContract(
            "ScreenVisual2DManager must be initialized before use.");
    }
    const std::filesystem::path normalized = path.lexically_normal();
    if (const ImageHandle registered = FindRegistered(normalized, fit))
        return registered;
    // The image registers under path also when it is the fallback's: the next lease of path finds it without
    // trying the file again, and the last lease to end forgets it.
    std::variant<ImageHandle, std::string> loaded = rendering_->LoadImageFile(normalized, fit, fallback);
    if (const ImageHandle* const image = std::get_if<ImageHandle>(&loaded))
        images_.emplace(Visual2DDetail::ImageCacheKey(normalized, ImageFitStep(fit)), *image);
    return loaded;
}

std::variant<ImageLease, std::string> ScreenVisual2DManager::TryLeaseImage(const std::filesystem::path& path,
                                                                           const ImageFit fit,
                                                                           const std::filesystem::path& fallback)
{
    if (sharedImages_)
        return sharedImages_->TryLeaseImage(path, fit, fallback);
    std::variant<ImageHandle, std::string> found = FindOrLoad(path, fit, fallback);
    if (std::string* const failure = std::get_if<std::string>(&found))
        return std::move(*failure);
    return AddLease(std::get<ImageHandle>(found));
}

ImageLease ScreenVisual2DManager::LeaseRegistered(const std::filesystem::path& path, const ImageFit fit)
{
    if (sharedImages_)
        return sharedImages_->LeaseRegistered(path, fit);
    if (rendering_ == nullptr)
        FailContract("ScreenVisual2DManager must be initialized before use.");
    return AddLease(FindRegistered(path.lexically_normal(), fit));
}

std::variant<ImageLease, std::string> ScreenVisual2DManager::LeasePixelImage(
    const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
{
    if (sharedImages_)
        return sharedImages_->LeasePixelImage(width, height, rgba8);
    if (rendering_ == nullptr)
        FailContract("Pixel images require an initialized Visual2D manager.");
    std::variant<ImageHandle, std::string> made = rendering_->CreatePixelImage(width, height, rgba8);
    if (std::string* const failure = std::get_if<std::string>(&made))
        return std::move(*failure);
    return AddLease(std::get<ImageHandle>(made));
}

std::variant<ImageLease, std::string> ScreenVisual2DManager::LeaseCanvasImage(
    const Visual2DCanvas& canvas, const std::uint32_t width, const std::uint32_t height)
{
    if (sharedImages_)
        return sharedImages_->LeaseCanvasImage(canvas, width, height);
    if (rendering_ == nullptr)
        FailContract("Canvas images require an initialized Visual2D manager.");
    std::variant<ImageHandle, std::string> made = rendering_->CreateCanvasImage(canvas, width, height);
    if (std::string* const failure = std::get_if<std::string>(&made))
        return std::move(*failure);
    return AddLease(std::get<ImageHandle>(made));
}

ImageAliasLease ScreenVisual2DManager::LeaseAlias(const std::filesystem::path& path, const ImageLease& target)
{
    if (sharedImages_)
        return sharedImages_->LeaseAlias(path, target);
    if (rendering_ == nullptr || !Owns(target))
        return {};
    const auto use = leases_.find(target.Get().value);
    if (use == leases_.end())
        return {};
    std::wstring key = Visual2DDetail::ImageCacheKey(path.lexically_normal());
    if (IsRegistered(key) || aliases_.contains(key))
        return {};
    aliases_.emplace(key, target.Get());
    ++use->second;
    return ImageAliasLease(*this, std::move(key), target.Get(), generation_);
}

bool ScreenVisual2DManager::Owns(const ImageLease& lease) const noexcept
{
    return lease.manager_ == this && lease.generation_ == generation_;
}

std::size_t ScreenVisual2DManager::LeaseCount(const ImageHandle image) const noexcept
{
    const auto found = leases_.find(image.value);
    return found == leases_.end() ? 0 : found->second;
}

std::size_t ScreenVisual2DManager::LiveLeases() const noexcept
{
    std::size_t total = 0;
    for (const auto& [image, count] : leases_)
    {
        static_cast<void>(image);
        total += count;
    }
    return total;
}

ImageLease ScreenVisual2DManager::AddLease(const ImageHandle image)
{
    if (!image)
        return {};
    ++leases_[image.value];
    return ImageLease(*this, image, generation_);
}

void ScreenVisual2DManager::EndLease(const ImageHandle image, const std::uint64_t generation) noexcept
{
    if (!image || generation != generation_)
        return;
    const auto found = leases_.find(image.value);
    if (found == leases_.end())
        return;
    // Every live lease counts once, so a count never runs out before its leases.
    assert(found->second > 0);
    if (found->second > 1)
    {
        --found->second;
        return;
    }
    Forget(image);
}

void ScreenVisual2DManager::EndAlias(const std::wstring_view pathKey, const ImageHandle target,
                                     const std::uint64_t generation) noexcept
{
    if (generation != generation_)
        return;
    const auto alias = aliases_.find(pathKey);
    if (alias != aliases_.end() && alias->second.value == target.value)
        aliases_.erase(alias);
    EndLease(target, generation);
}

void ScreenVisual2DManager::Forget(const ImageHandle image) noexcept
{
    const auto same = [image](const auto& entry) { return entry.second.value == image.value; };
    std::erase_if(images_, same);
    std::erase_if(aliases_, same);
    leases_.erase(image.value);
    if (rendering_ != nullptr)
        rendering_->ReleaseImage(image);
}

bool ScreenVisual2DManager::IsRegistered(const std::wstring_view pathKey) const
{
    if (images_.contains(pathKey))
        return true;
    // The path's stepped keys (ImageCacheKey(path, step)) sort together after "<path>|".
    std::wstring stepped{pathKey};
    stepped += L'|';
    const auto next = images_.lower_bound(stepped);
    return next != images_.end() && next->first.starts_with(stepped);
}

std::optional<Size> ScreenVisual2DManager::GetImageSize(
    const ImageHandle image) const noexcept
{
    return rendering_ == nullptr ? std::nullopt : rendering_->GetImageSize(image);
}

ImagePreparationStatus ScreenVisual2DManager::GetImageStatus(const ImageHandle image) const
{
    if (rendering_ == nullptr)
        return std::string("The image has no renderer.");
    return rendering_->ImageStatus(image);
}

void ScreenVisual2DManager::Update(const double elapsedSeconds)
{
    for (auto& [id, entry] : canvases_)
    {
        static_cast<void>(id);
        if (entry.visible)
        {
            entry.canvas.Update(elapsedSeconds);
        }
    }
}

void ScreenVisual2DManager::Render(
    const RenderContext& context)
{
    if (rendering_ == nullptr)
    {
        return;
    }
    for (const auto& [id, entry] : canvases_)
    {
        static_cast<void>(id);
        if (entry.visible)
        {
            rendering_->SubmitScreen(
                entry.canvas,
                context,
                entry.screenOrigin,
                entry.zOrder);
        }
    }
}

void ScreenVisual2DManager::OnResize(
    const std::uint32_t width,
    const std::uint32_t height)
{
    viewportSize_ = {
        static_cast<float>(width),
        static_cast<float>(height)};
    for (auto& [id, entry] : canvases_)
    {
        static_cast<void>(id);
        entry.canvas.SetViewportSize(viewportSize_);
    }
}

std::size_t ScreenVisual2DManager::CanvasCount() const noexcept
{
    return canvases_.size();
}

std::size_t ScreenVisual2DManager::ImageCount() const noexcept
{
    return images_.size() + aliases_.size();
}

} // namespace PhantomCore

#include "Visual2D/ScreenVisual2DManager.h"
#include "Visual2D/ImageCacheKey.h"

#include "Visual2D/Visual2DRendering.h"

#include <algorithm>
#include <cwctype>
#include <stdexcept>
#include <utility>


namespace PhantomCore
{
ScreenCanvasHandle::ScreenCanvasHandle(
    ScreenVisual2DManager& manager,
    const ScreenCanvasId id) noexcept
    : manager_(&manager), id_(id)
{
}

ScreenCanvasHandle::~ScreenCanvasHandle()
{
    Reset();
}

ScreenCanvasHandle::ScreenCanvasHandle(
    ScreenCanvasHandle&& other) noexcept
    : manager_(std::exchange(other.manager_, nullptr)),
      id_(std::exchange(other.id_, InvalidScreenCanvasId))
{
}

ScreenCanvasHandle& ScreenCanvasHandle::operator=(
    ScreenCanvasHandle&& other) noexcept
{
    if (this != &other)
    {
        Reset();
        manager_ = std::exchange(other.manager_, nullptr);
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
    manager_ = nullptr;
    id_ = InvalidScreenCanvasId;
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
        throw std::logic_error(
            "ScreenVisual2DManager is already initialized.");
    }
    rendering_ = &rendering;
    viewportSize_ = viewportSize;
}

void ScreenVisual2DManager::Shutdown() noexcept
{
    canvases_.clear();
    images_.clear();
    aliases_.clear();
    rendering_ = nullptr;
    viewportSize_ = {};
}

ScreenCanvasId ScreenVisual2DManager::CreateCanvas(
    const ScreenCanvasSettings& settings)
{
    if (rendering_ == nullptr)
    {
        throw std::logic_error(
            "ScreenVisual2DManager must be initialized before use.");
    }
    if (nextCanvasId_ == InvalidScreenCanvasId)
    {
        throw std::overflow_error("Screen Canvas IDs are exhausted.");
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
    return const_cast<ScreenVisual2DManager*>(this)->FindCanvas(id);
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

std::variant<ImageHandle, std::string> ScreenVisual2DManager::TryRegisterImage(
    const std::filesystem::path& path, const ImageFit fit)
{
    if (rendering_ == nullptr)
    {
        throw std::logic_error(
            "ScreenVisual2DManager must be initialized before use.");
    }
    const std::filesystem::path normalized = path.lexically_normal();
    // An aliased path answers every fit with its alias and is never opened.
    if (const auto alias = aliases_.find(Visual2DDetail::ImageCacheKey(normalized)); alias != aliases_.end())
        return alias->second;
    const std::wstring key = Visual2DDetail::ImageCacheKey(normalized, ImageFitStep(fit));
    const auto cached = images_.find(key);
    if (cached != images_.end())
    {
        return cached->second;
    }
    std::variant<ImageHandle, std::string> loaded = rendering_->LoadImageFile(normalized, fit);
    if (const ImageHandle* const image = std::get_if<ImageHandle>(&loaded))
        images_.emplace(key, *image);
    return loaded;
}

ImageHandle ScreenVisual2DManager::RegisterImage(
    const std::filesystem::path& path, const ImageFit fit)
{
    std::variant<ImageHandle, std::string> registered = TryRegisterImage(path, fit);
    if (std::string* const failure = std::get_if<std::string>(&registered))
        throw std::runtime_error(std::move(*failure));
    return std::get<ImageHandle>(registered);
}

bool ScreenVisual2DManager::AliasImage(const std::filesystem::path& path, const ImageHandle image)
{
    std::wstring key = Visual2DDetail::ImageCacheKey(path.lexically_normal());
    if (IsRegistered(key))
        return false;
    return aliases_.emplace(std::move(key), image).second;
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

std::variant<ImageHandle, std::string> ScreenVisual2DManager::CreatePixelImage(
    const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
{
    if (rendering_ == nullptr)
        throw std::logic_error("Pixel images require an initialized Visual2D manager.");
    return rendering_->CreatePixelImage(width, height, rgba8);
}

void ScreenVisual2DManager::ReleaseImage(const ImageHandle image) noexcept
{
    // A released file image is loaded again (a new handle) by its path's next RegisterImage.
    if (image)
    {
        const auto same = [image](const auto& entry) { return entry.second.value == image.value; };
        std::erase_if(images_, same);
        std::erase_if(aliases_, same);
    }
    if (rendering_ != nullptr)
        rendering_->ReleaseImage(image);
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

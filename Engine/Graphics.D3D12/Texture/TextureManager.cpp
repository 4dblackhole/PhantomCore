#include "Texture/TextureManager.h"
#include <atomic>
#include <unordered_map>
#include "Texture/D3D12TextureRendering.h"
#include "Renderer/D3D12Error.h"
#include "Renderer/FenceWait.h"
#include "Renderer/MappedBuffer.h"
#include "Renderer/FrameDrawRecord.h"
#include "Renderer/D3D12ResourceDescriptions.h"
#include "Rendering/ImageMipChain.h"
#include "System/BackgroundWork.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <deque>
#include <future>
#include <map>

#include <algorithm>
#include <cmath>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#pragma comment(lib, "windowscodecs.lib")

namespace PhantomCore
{
using Microsoft::WRL::ComPtr;


namespace
{
    // The one shader-visible heap of the renderer. Texture sets, mesh material sets and the glyph atlases of
    // screen and texture text each take blocks of MaxTexturesPerSet from its first region.
    constexpr std::uint32_t DescriptorBlockRegion = 4096;
    constexpr std::uint32_t DescriptorBlockCount = DescriptorBlockRegion / MaxTexturesPerSet;
    // A render target samples one texture, so it takes one descriptor of the second region instead of a block
    // (a block again only when this region is full). Its table is still MaxTexturesPerSet wide, so the region
    // ends with MaxTexturesPerSet - 1 null descriptors: a table that starts at the last slot reads them, never past
    // the heap. Every descriptor of the region and its guard stays a valid view or a null view.
    constexpr std::uint32_t SingleDescriptorCapacity = 256;
    constexpr std::uint32_t SingleDescriptorStart = DescriptorBlockRegion;
    constexpr std::uint32_t DescriptorHeapCapacity =
        DescriptorBlockRegion + SingleDescriptorCapacity + MaxTexturesPerSet - 1;

    // Decoded images fit a D3D12 texture side and a budget of 64 million pixels (256 MB of RGBA8, about 341 MB with
    // the mip chain, and as much again in the upload buffer): larger files are scaled down to fit, keeping their
    // aspect ratio.
    constexpr std::uint64_t DecodedPixelBudget = 8192ULL * 8192ULL;

    struct DecodedImageSize
    {
        UINT width{};
        UINT height{};
    };

    [[nodiscard]] DecodedImageSize FitDecodedImage(const UINT width, const UINT height) noexcept
    {
        constexpr double side = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
        const double pixels = static_cast<double>(width) * static_cast<double>(height);
        double scale = std::min({1.0, side / width, side / height});
        scale = std::min(scale, std::sqrt(static_cast<double>(DecodedPixelBudget) / pixels));
        if (scale >= 1.0)
            return {width, height};
        const auto scaled = [scale](const UINT value)
        { return static_cast<UINT>(std::clamp(std::floor(value * scale), 1.0, side)); };
        return {scaled(width), scaled(height)};
    }

    void WriteNullShaderView(ID3D12Device& device, const D3D12_CPU_DESCRIPTOR_HANDLE descriptor) noexcept
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC nullView{};
        nullView.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        nullView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        nullView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        nullView.Texture2D.MipLevels = 1;
        device.CreateShaderResourceView(nullptr, &nullView, descriptor);
    }

    using D3D12Detail::BufferDescription;

    [[nodiscard]] D3D12_RESOURCE_DESC TextureDescription(
        const std::uint32_t width,
        const std::uint32_t height,
        const std::uint16_t mipLevels = 1) noexcept
    {
        D3D12_RESOURCE_DESC description{};
        description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        description.Width = width;
        description.Height = height;
        description.DepthOrArraySize = 1;
        description.MipLevels = mipLevels;
        description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        return description;
    }

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE OffsetCpuDescriptor(
        D3D12_CPU_DESCRIPTOR_HANDLE start,
        const std::uint32_t index,
        const std::uint32_t descriptorSize) noexcept
    {
        start.ptr += static_cast<SIZE_T>(index) * descriptorSize;
        return start;
    }

    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE OffsetGpuDescriptor(
        D3D12_GPU_DESCRIPTOR_HANDLE start,
        const std::uint32_t index,
        const std::uint32_t descriptorSize) noexcept
    {
        start.ptr += static_cast<UINT64>(index) * descriptorSize;
        return start;
    }

    // Backend allocations live only in this translation unit. Public
    // handles expose metadata and lifetime without leaking D3D12 state or
    // privileged access to private fields.
    class D3D12TextureSet final : public TextureSet
    {
    public:
        void Append(
            const TextureInfo info,
            ComPtr<ID3D12Resource> resource)
        {
            AppendInfo(info);
            resources.push_back(std::move(resource));
        }

        // Returns the texture that held the slot: the caller keeps it until the GPU is past it.
        [[nodiscard]] ComPtr<ID3D12Resource> Replace(
            const std::size_t index,
            const TextureInfo info,
            ComPtr<ID3D12Resource> resource)
        {
            ReplaceInfo(index, info);
            return std::exchange(resources.at(index), std::move(resource));
        }

        std::vector<ComPtr<ID3D12Resource>> resources;
        // Frame and upload owners retain this lease through their fences.
        std::shared_ptr<const void> descriptorAllocation;
        D3D12_CPU_DESCRIPTOR_HANDLE cpuDescriptorStart{};
        D3D12_GPU_DESCRIPTOR_HANDLE gpuDescriptorStart{};
    };

    class D3D12RenderTargetTexture final : public RenderTargetTexture
    {
    public:
        [[nodiscard]] const TextureSetHandle& Textures()
            const noexcept override
        {
            return textures;
        }

        [[nodiscard]] std::uint32_t Width() const noexcept override
        {
            return width;
        }

        [[nodiscard]] std::uint32_t Height() const noexcept override
        {
            return height;
        }

        TextureSetHandle textures;
        // The texture of textures' only slot, held here as well so the barrier and view code reaches it directly.
        ComPtr<ID3D12Resource> resource;
        ComPtr<ID3D12DescriptorHeap> rtvHeap;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        D3D12_RESOURCE_STATES state{
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        std::uint32_t width{};
        std::uint32_t height{};
    };

    [[nodiscard]] const D3D12TextureSet& RequireTextureSet(
        const TextureSetHandle& textureSet)
    {
        const auto* concrete = dynamic_cast<const D3D12TextureSet*>(
            textureSet.get());
        if (concrete == nullptr)
        {
            throw std::invalid_argument(
                "The texture set was not created by this D3D12 backend.");
        }
        return *concrete;
    }

    [[nodiscard]] D3D12TextureSet& RequireTextureSet(
        TextureSet& textureSet)
    {
        auto* concrete = dynamic_cast<D3D12TextureSet*>(&textureSet);
        if (concrete == nullptr)
        {
            throw std::invalid_argument(
                "The texture set was not created by this D3D12 backend.");
        }
        return *concrete;
    }

    [[nodiscard]] D3D12RenderTargetTexture& RequireRenderTarget(
        const RenderTargetTextureHandle& target)
    {
        auto* concrete = dynamic_cast<D3D12RenderTargetTexture*>(
            target.get());
        if (concrete == nullptr)
        {
            throw std::invalid_argument(
                "The render target was not created by this D3D12 backend.");
        }
        return *concrete;
    }

}

struct TextureManager::Impl final
{
    // An image file's pixels and its smaller levels (ImageMipChain), in one buffer, level 0 first.
    struct DecodedImage final
    {
        std::uint32_t width{};
        std::uint32_t height{};
        std::vector<MipLevel> levels;
        std::vector<std::byte> pixels;
    };
    // The pixels of an image file, or why the file could not be read or decoded.
    using DecodeResult = std::variant<DecodedImage, std::string>;
    // Tightly packed RGBA8 rows, top row first, borrowed for one upload: one level (pixel images), or a file's chain
    // whose levels say where each starts.
    struct PixelView final
    {
        std::uint32_t width{};
        std::uint32_t height{};
        std::span<const std::byte> pixels;
        std::span<const MipLevel> levels;
        [[nodiscard]] std::uint16_t MipCount() const noexcept
        {
            return static_cast<std::uint16_t>(levels.empty() ? 1 : levels.size());
        }
    };
    [[nodiscard]] static PixelView View(const DecodedImage& image) noexcept
    {
        return {image.width, image.height, image.pixels, image.levels};
    }
    // An upload buffer that holds each level's rows at the texture's copy footprint for that level.
    struct FilledUpload final
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints;
    };

    Impl() = default;
    ~Impl();

    void Initialize(
        ID3D12Device& device,
        ID3D12CommandQueue& commandQueue,
        D3D12Detail::FrameDrawRecorder* frameDraws);
    void Shutdown() noexcept;
    [[nodiscard]] ImagePreparationStatus PrepareImages(std::span<const std::filesystem::path> paths);
    void CollectCompletedUploads();

    [[nodiscard]] std::variant<TextureSetHandle, std::string> LoadTextureSet(
        std::span<const std::filesystem::path> paths);
    // Adds one independently sized texture to an existing descriptor
    // table without allocating another 64-entry block. The returned
    // handle aliases the same TextureSet and remains valid for materials
    // that already reference it.
    [[nodiscard]] std::variant<TextureSetHandle, std::string> AppendTexture(
        const TextureSetHandle& textureSet,
        const std::filesystem::path& path);
    [[nodiscard]] RenderTargetTextureHandle CreateRenderTargetTexture(
        std::uint32_t width,
        std::uint32_t height);
    // Uploads RGBA8 pixels into a new set, the next slot of a set, or an existing slot.
    [[nodiscard]] TextureSetHandle UploadPixels(
        const TextureSetHandle& textureSet,
        std::optional<std::size_t> replacedIndex,
        std::uint32_t width,
        std::uint32_t height,
        std::span<const std::uint8_t> rgba8);
    // Decodes an image file (or takes its prepared pixels) into an existing slot.
    [[nodiscard]] std::optional<std::string> ReplaceTexture(
        const TextureSetHandle& textureSet,
        std::size_t index,
        const std::filesystem::path& path);

    [[nodiscard]] ID3D12DescriptorHeap* DescriptorHeap() const noexcept;
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptorStart(
        const TextureSetHandle& textureSet) const;
    [[nodiscard]] TextureDescriptorBlock AcquireDescriptorBlock();
    [[nodiscard]] TextureDescriptorUsage DescriptorUsage() const noexcept;

    // TextureManager owns render-target resource state and descriptor
    // details. Render features request a pass without reaching into the
    // concrete RenderTargetTexture implementation.
    void BeginRenderTargetPass(
        ID3D12GraphicsCommandList& commandList,
        const RenderTargetTextureHandle& target,
        const Float4& clearColor);
    void EndRenderTargetPass(
        ID3D12GraphicsCommandList& commandList,
        const RenderTargetTextureHandle& target);

    void RequireOwnerThread() const;
    void RegisterTextureSet(const std::shared_ptr<D3D12TextureSet>& textureSet);
    [[nodiscard]] std::shared_ptr<D3D12TextureSet> RequireOwnedTextureSet(
        const TextureSetHandle& textureSet) const;

    struct DescriptorBlockPool;

    void ValidateTextureSetRequest(
        std::span<const std::filesystem::path> paths) const;
    // A file that is missing or does not decode is a result; only a failing WIC factory throws.
    [[nodiscard]] static DecodeResult DecodeImage(
        const std::filesystem::path& path);
    [[nodiscard]] DecodeResult TakePreparedImage(const std::filesystem::path &path);
    void PollPreparation();
    // The steps of PrepareImages: the first reported failure of the requested paths, the
    // paths with nothing prepared yet, and the worker that decodes them.
    [[nodiscard]] std::optional<std::string> TakeReportedFailure(std::span<const std::filesystem::path> paths);
    [[nodiscard]] std::vector<std::filesystem::path> MissingPaths(std::span<const std::filesystem::path> paths) const;
    void StartPreparation(std::vector<std::filesystem::path> paths);
    void ReleasePreparedImages(std::span<const std::filesystem::path> paths);
    void BeginUploadCommands();
    // Opens the upload list, records into it and closes it (closeOperation names a failed Close). A failure while
    // recording closes the list too: it was never submitted, so the next Reset is legal without a fence.
    template <typename Record>
    void RecordUploadCommands(const char* const closeOperation, Record&& record)
    {
        BeginUploadCommands();
        try
        {
            record();
            D3D12Detail::ThrowIfFailed(uploadCommandList_->Close(), closeOperation);
        }
        catch (...)
        {
            uploadCommandList_->Close();
            throw;
        }
    }
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE
        InitializeDescriptorBlock(TextureSet& textureSet);
    // One descriptor of the render-target region, or a whole block when that region is full.
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE
        InitializeRenderTargetDescriptor(TextureSet& textureSet);
    void AssignDescriptors(D3D12TextureSet& textureSet, std::shared_ptr<const void> lease, std::uint32_t offset);
    void RecordTextureUpload(
        const PixelView& image,
        std::size_t descriptorIndex,
        D3D12_CPU_DESCRIPTOR_HANDLE descriptorBlockStart,
        TextureSet& textureSet,
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>&
            uploadBuffers);
    // The steps of RecordTextureUpload, in its order.
    [[nodiscard]] Microsoft::WRL::ComPtr<ID3D12Resource> CreateImageTexture(
        const D3D12_RESOURCE_DESC& description) const;
    [[nodiscard]] FilledUpload CreateFilledUpload(
        const PixelView& image, const D3D12_RESOURCE_DESC& textureDescription) const;
    void RecordCopyToTexture(const FilledUpload& upload, ID3D12Resource& texture);
    void WriteShaderView(ID3D12Resource& texture, D3D12_CPU_DESCRIPTOR_HANDLE descriptor) const;
    void ExecuteUpload(std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> buffers, TextureSetHandle target);
    // Uploads pixels into a new set (null), the next slot of a set, or the replaced slot.
    [[nodiscard]] TextureSetHandle UploadImage(
        const TextureSetHandle& textureSet,
        std::optional<std::size_t> replacedIndex,
        const PixelView& image);
    // An upload the queue may still run. Until its fence completes it keeps the allocator and list that recorded
    // it, the upload buffers (and a texture its slot replaced) and the destination set alive on the CPU. Later
    // draws use the same queue, which orders them after the copy.
    struct PendingUpload
    {
        // Empty when the signal failed; Shutdown signals once more before it waits.
        std::optional<std::uint64_t> fence;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> buffers;
        TextureSetHandle target;
    };
    std::deque<PendingUpload> pendingUploads_;
    // A prepared path holds its pixels or the reason it did not decode. Each request reads only the paths it
    // asked for, so a failure reaches the caller that asked for that image and no other one.
    using PreparedImage = DecodeResult;
    std::map<std::filesystem::path, PreparedImage> preparedImages_;
    std::future<decltype(preparedImages_)> preparation_;
    std::vector<std::filesystem::path> preparingPaths_;
    // Released while their decoding was still running: dropped when it arrives.
    std::vector<std::filesystem::path> releasedWhilePreparing_;

    // Borrowed from D3D12Renderer, which owns the device and queue and releases this manager (through its
    // MeshRenderSystem) before either of them; Shutdown clears both.
    ID3D12Device* device_{};
    ID3D12CommandQueue* commandQueue_{};
    // Lent by the renderer, which outlives this manager.
    D3D12Detail::FrameDrawRecorder* frameDraws_{};
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptorHeap_;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> uploadAllocator_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> uploadCommandList_;
    Microsoft::WRL::ComPtr<ID3D12Fence> uploadFence_;
    D3D12Detail::UniqueHandle uploadFenceEvent_;
    std::uint64_t nextUploadFenceValue_{1};
    std::uint32_t descriptorSize_{};
    std::shared_ptr<DescriptorBlockPool> descriptorBlocks_;
    bool initialized_{};
    std::atomic<DWORD> ownerThreadId_{};
    std::unordered_map<const TextureSet*, std::weak_ptr<D3D12TextureSet>> ownedTextureSets_;
};

struct TextureManager::Impl::DescriptorBlockPool final
{
    struct Lease final
    {
        std::shared_ptr<DescriptorBlockPool> pool;
        std::uint32_t offset{};
        bool single{};
        ~Lease()
        {
            const std::lock_guard lock(pool->mutex);
            if (!single)
            {
                pool->used[offset / MaxTexturesPerSet] = false;
                return;
            }
            // The holders kept this lease until no recorded frame reads the view, so it can be cleared now. A
            // neighbouring render target table then reads a null view here, never a released texture.
            WriteNullShaderView(*pool->device.Get(), pool->CpuDescriptor(offset));
            pool->singleUsed[offset - SingleDescriptorStart] = false;
        }
    };

    std::shared_ptr<Lease> Acquire(const std::shared_ptr<DescriptorBlockPool>& owner)
    {
        const std::lock_guard lock(mutex);
        const auto available = std::ranges::find(used, false);
        if (available == used.end())
            throw std::runtime_error("The texture descriptor heap has no free material block.");
        auto lease = std::make_shared<Lease>();
        lease->pool = owner;
        lease->offset = static_cast<std::uint32_t>(available - used.begin()) * MaxTexturesPerSet;
        *available = true;
        return lease;
    }

    // Null when every render-target descriptor is in use.
    std::shared_ptr<Lease> AcquireSingle(const std::shared_ptr<DescriptorBlockPool>& owner)
    {
        const std::lock_guard lock(mutex);
        const auto available = std::ranges::find(singleUsed, false);
        if (available == singleUsed.end())
            return nullptr;
        auto lease = std::make_shared<Lease>();
        lease->pool = owner;
        lease->offset = SingleDescriptorStart + static_cast<std::uint32_t>(available - singleUsed.begin());
        lease->single = true;
        *available = true;
        return lease;
    }

    [[nodiscard]] TextureDescriptorUsage Usage() const
    {
        const std::lock_guard lock(mutex);
        TextureDescriptorUsage usage;
        usage.blocksInUse = static_cast<std::uint32_t>(std::ranges::count(used, true));
        usage.blockCapacity = DescriptorBlockCount;
        usage.renderTargetDescriptorsInUse = static_cast<std::uint32_t>(std::ranges::count(singleUsed, true));
        usage.renderTargetDescriptorCapacity = SingleDescriptorCapacity;
        return usage;
    }

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptor(const std::uint32_t offset) const noexcept
    {
        return OffsetCpuDescriptor(heap->GetCPUDescriptorHandleForHeapStart(), offset, descriptorSize);
    }

    // A lease may outlive its manager, or be released on another thread (CreateShaderResourceView is free
    // threaded). It always returns to its original heap generation, whose heap and device it keeps alive.
    ComPtr<ID3D12DescriptorHeap> heap;
    ComPtr<ID3D12Device> device;
    std::uint32_t descriptorSize{};
    // Leases are released on any thread; Usage only reads under the lock.
    mutable std::mutex mutex;
    std::array<bool, DescriptorBlockCount> used{};
    std::array<bool, SingleDescriptorCapacity> singleUsed{};
};

TextureSet::~TextureSet() = default;

void TextureSet::AppendInfo(const TextureInfo info)
{
    textureInfo_.push_back(info);
}

void TextureSet::ReplaceInfo(const std::size_t index, const TextureInfo info)
{
    textureInfo_.at(index) = info;
}

std::size_t TextureSet::Size() const noexcept
{
    return textureInfo_.size();
}

const TextureInfo& TextureSet::Info(const std::size_t index) const
{
    if (index >= textureInfo_.size())
    {
        throw std::out_of_range("TextureSet index is out of range.");
    }
    return textureInfo_[index];
}

UvTransform TextureSet::MakeCoverUvTransform(
    const std::size_t index,
    const float targetAspectRatio) const
{
    if (targetAspectRatio <= 0.0F)
    {
        throw std::invalid_argument(
            "The target UV aspect ratio must be positive.");
    }

    const TextureInfo& info = Info(index);
    const float sourceAspectRatio =
        static_cast<float>(info.width) /
        static_cast<float>(info.height);

    UvTransform transform{};
    if (sourceAspectRatio > targetAspectRatio)
    {
        transform.scale.x =
            targetAspectRatio / sourceAspectRatio;
        transform.offset.x =
            (1.0F - transform.scale.x) * 0.5F;
    }
    else if (sourceAspectRatio < targetAspectRatio)
    {
        transform.scale.y =
            sourceAspectRatio / targetAspectRatio;
        transform.offset.y =
            (1.0F - transform.scale.y) * 0.5F;
    }
    return transform;
}

RenderTargetTexture::~RenderTargetTexture() = default;

void TextureManager::Impl::PollPreparation()
{
    if (!preparation_.valid() || preparation_.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
        return;
    std::map<std::filesystem::path, PreparedImage> finished;
    try
    {
        finished = preparation_.get();
    }
    catch (const std::exception &error)
    {
        // The whole job failed (its COM apartment, the WIC factory, memory): every path it held reports that.
        for (const auto &path : preparingPaths_)
            finished.insert_or_assign(path, PreparedImage{std::in_place_type<std::string>, error.what()});
    }
    for (auto &[path, prepared] : finished)
        if (std::ranges::find(releasedWhilePreparing_, path) == releasedWhilePreparing_.end())
            preparedImages_.insert_or_assign(path, std::move(prepared));
    preparingPaths_.clear();
    releasedWhilePreparing_.clear();
}

ImagePreparationStatus TextureManager::Impl::PrepareImages(const std::span<const std::filesystem::path> paths)
{
    RequireOwnerThread();
    if (!initialized_)
        throw std::logic_error("Image preparation requires an initialized texture manager.");
    PollPreparation();
    if (auto failure = TakeReportedFailure(paths))
        return std::move(*failure);
    std::vector<std::filesystem::path> missing = MissingPaths(paths);
    if (missing.empty())
        return ImagePreparation::Ready;
    // One preparation runs at a time; a request made meanwhile starts when it is done.
    if (!preparation_.valid())
        StartPreparation(std::move(missing));
    return ImagePreparation::Pending;
}

std::optional<std::string> TextureManager::Impl::TakeReportedFailure(const std::span<const std::filesystem::path> paths)
{
    // A failure of a requested path is reported once and forgotten, like a taken image.
    std::optional<std::string> first;
    for (const auto &path : paths)
    {
        const auto failed = preparedImages_.find(path.lexically_normal());
        if (failed == preparedImages_.end())
            continue;
        std::string *const failure = std::get_if<std::string>(&failed->second);
        if (failure == nullptr || failure->empty())
            continue;
        if (!first)
            first = std::move(*failure);
        preparedImages_.erase(failed);
    }
    return first;
}

std::vector<std::filesystem::path> TextureManager::Impl::MissingPaths(
    const std::span<const std::filesystem::path> paths) const
{
    std::vector<std::filesystem::path> missing;
    for (const auto &path : paths)
        if (!preparedImages_.contains(path.lexically_normal()))
            missing.push_back(path.lexically_normal());
    return missing;
}

void TextureManager::Impl::StartPreparation(std::vector<std::filesystem::path> paths)
{
    preparingPaths_ = paths;
    preparation_ = std::async(std::launch::async,
                              [paths = std::move(paths)]
                              {
                                  const BackgroundWork work("prepare images");
                                  const auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                                  D3D12Detail::ThrowIfFailed(result, "Initialize image preparation COM apartment");
                                  const struct Apartment
                                  {
                                      ~Apartment()
                                      {
                                          CoUninitialize();
                                      }
                                  } apartment;
                                  // A file that does not decode keeps its reason; anything that throws fails the
                                  // whole job (PollPreparation).
                                  std::map<std::filesystem::path, PreparedImage> decoded;
                                  for (const auto &path : paths)
                                      decoded.emplace(path, DecodeImage(path));
                                  return decoded;
                              });
}

void TextureManager::Impl::ReleasePreparedImages(const std::span<const std::filesystem::path> paths)
{
    RequireOwnerThread();
    for (const auto &path : paths)
    {
        const auto normal = path.lexically_normal();
        preparedImages_.erase(normal);
        if (std::ranges::find(preparingPaths_, normal) != preparingPaths_.end())
            releasedWhilePreparing_.push_back(normal);
    }
}

TextureManager::Impl::DecodeResult TextureManager::Impl::TakePreparedImage(const std::filesystem::path &path)
{
    PollPreparation();
    // A prepared path gives its pixels, or the reason it did not decode, to this caller.
    if (auto cached = preparedImages_.find(path.lexically_normal()); cached != preparedImages_.end())
    {
        DecodeResult prepared = std::move(cached->second);
        preparedImages_.erase(cached);
        return prepared;
    }
    return DecodeImage(path);
}

void TextureManager::Impl::RequireOwnerThread() const
{
    const auto owner = ownerThreadId_.load(std::memory_order_acquire);
    if (owner != 0 && owner != GetCurrentThreadId())
        throw std::logic_error("Texture operations require the renderer owner thread.");
}

void TextureManager::Impl::RegisterTextureSet(const std::shared_ptr<D3D12TextureSet>& textureSet)
{
    std::erase_if(ownedTextureSets_, [](const auto& entry) { return entry.second.expired(); });
    ownedTextureSets_.insert_or_assign(textureSet.get(), textureSet);
}

std::shared_ptr<D3D12TextureSet> TextureManager::Impl::RequireOwnedTextureSet(
    const TextureSetHandle& textureSet) const
{
    const auto found = ownedTextureSets_.find(textureSet.get());
    auto owned = found == ownedTextureSets_.end() ? nullptr : found->second.lock();
    if (!owned)
        throw std::invalid_argument("The texture set does not belong to this texture manager generation.");
    return owned;
}

TextureManager::Impl::~Impl()
{
    Shutdown();
}

void TextureManager::Impl::Initialize(
    ID3D12Device& device,
    ID3D12CommandQueue& commandQueue,
    D3D12Detail::FrameDrawRecorder* const frameDraws)
{
    RequireOwnerThread();
    if (initialized_)
    {
        throw std::logic_error(
            "TextureManager is already initialized.");
    }

    device_ = &device;
    commandQueue_ = &commandQueue;
    frameDraws_ = frameDraws;
    try
    {
        D3D12_DESCRIPTOR_HEAP_DESC heapDescription{};
        heapDescription.Type =
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDescription.NumDescriptors = DescriptorHeapCapacity;
        heapDescription.Flags =
            D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        D3D12Detail::ThrowIfFailed(
            device.CreateDescriptorHeap(
                &heapDescription,
                IID_PPV_ARGS(
                    descriptorHeap_.ReleaseAndGetAddressOf())),
            "Create texture descriptor heap");
        D3D12Detail::SetDebugName(*descriptorHeap_.Get(), L"Texture views");
        descriptorSize_ = device.GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        descriptorBlocks_ = std::make_shared<DescriptorBlockPool>();
        descriptorBlocks_->heap = descriptorHeap_;
        descriptorBlocks_->device = &device;
        descriptorBlocks_->descriptorSize = descriptorSize_;
        // The render-target region and its guard hold null views until a render target writes its own.
        for (std::uint32_t index = SingleDescriptorStart; index < DescriptorHeapCapacity; ++index)
            WriteNullShaderView(device, descriptorBlocks_->CpuDescriptor(index));

        D3D12Detail::ThrowIfFailed(
            device.CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT,
                IID_PPV_ARGS(
                    uploadAllocator_.ReleaseAndGetAddressOf())),
            "Create texture upload command allocator");
        D3D12Detail::SetDebugName(*uploadAllocator_.Get(), L"Texture upload allocator");
        D3D12Detail::ThrowIfFailed(
            device.CreateCommandList(
                0,
                D3D12_COMMAND_LIST_TYPE_DIRECT,
                uploadAllocator_.Get(),
                nullptr,
                IID_PPV_ARGS(
                    uploadCommandList_.ReleaseAndGetAddressOf())),
            "Create texture upload command list");
        D3D12Detail::ThrowIfFailed(
            uploadCommandList_->Close(),
            "Close initial texture upload command list");

        D3D12Detail::ThrowIfFailed(
            device.CreateFence(
                0,
                D3D12_FENCE_FLAG_NONE,
                IID_PPV_ARGS(uploadFence_.ReleaseAndGetAddressOf())),
            "Create texture upload fence");
        D3D12Detail::SetDebugName(*uploadFence_.Get(), L"Texture upload fence");
        uploadFenceEvent_.Reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!uploadFenceEvent_)
        {
            throw std::runtime_error(
                "CreateEventW failed for texture uploads.");
        }

        initialized_ = true;
        ownerThreadId_.store(GetCurrentThreadId(), std::memory_order_release);
    }
    catch (...)
    {
        Shutdown();
        throw;
    }
}

void TextureManager::Impl::Shutdown() noexcept
{
    // The worker owns only copied paths. Join at teardown, never in a frame,
    // so a subsequent Initialize cannot consume an earlier preparation job.
    if (preparation_.valid())
    {
        try
        {
            static_cast<void>(preparation_.get());
        }
        catch (...)
        {
        }
    }
    const bool canSignal = commandQueue_ && uploadFence_;
    if (!pendingUploads_.empty() && !pendingUploads_.back().fence && canSignal)
    {
        // A failed submission signal must not leave an unreachable fence
        // that Shutdown waits on forever. Retry once while resources live.
        const auto fence = nextUploadFenceValue_++;
        if (SUCCEEDED(commandQueue_->Signal(uploadFence_.Get(), fence)))
            pendingUploads_.back().fence = fence;
    }
    const bool canWait = uploadFence_ && uploadFenceEvent_;
    const bool lastUploadSignaled = !pendingUploads_.empty() && pendingUploads_.back().fence.has_value();
    if (canWait && lastUploadSignaled && uploadFence_->GetCompletedValue() < *pendingUploads_.back().fence)
    {
        // A lost or hung-and-removed device ends the wait as well; its uploads are released either way.
        static_cast<void>(D3D12Detail::WaitForFenceValue(
            *device_, *uploadFence_.Get(), uploadFenceEvent_.Get(), *pendingUploads_.back().fence));
    }
    pendingUploads_.clear();
    preparedImages_.clear();
    preparingPaths_.clear();
    releasedWhilePreparing_.clear();
    uploadFenceEvent_.Reset();

    uploadFence_.Reset();
    uploadCommandList_.Reset();
    uploadAllocator_.Reset();
    descriptorHeap_.Reset();
    device_ = nullptr;
    commandQueue_ = nullptr;
    frameDraws_ = nullptr;
    nextUploadFenceValue_ = 1;
    descriptorSize_ = 0;
    descriptorBlocks_.reset();
    ownedTextureSets_.clear();
    initialized_ = false;
    ownerThreadId_.store(0, std::memory_order_release);
}

std::variant<TextureSetHandle, std::string> TextureManager::Impl::LoadTextureSet(
    const std::span<const std::filesystem::path> paths)
{
    RequireOwnerThread();
    ValidateTextureSetRequest(paths);

    // Decode first so a bad file cannot leave an open D3D12 upload list. The first file that does not decode
    // ends the request; the paths after it are not taken.
    std::vector<DecodedImage> decodedImages;
    decodedImages.reserve(paths.size());
    for (const std::filesystem::path& path : paths)
    {
        DecodeResult decoded = TakePreparedImage(path);
        if (std::string* const failure = std::get_if<std::string>(&decoded))
            return std::move(*failure);
        decodedImages.push_back(std::get<DecodedImage>(std::move(decoded)));
    }

    auto textureSet = std::make_shared<D3D12TextureSet>();
    textureSet->resources.reserve(decodedImages.size());
    std::vector<ComPtr<ID3D12Resource>> uploadBuffers;
    uploadBuffers.reserve(decodedImages.size());
    const D3D12_CPU_DESCRIPTOR_HANDLE cpuBlockStart =
        InitializeDescriptorBlock(*textureSet);
    RecordUploadCommands("Close texture upload command list", [&]
    {
        for (std::size_t index = 0;
             index < decodedImages.size();
             ++index)
        {
            RecordTextureUpload(
                View(decodedImages[index]),
                index,
                cpuBlockStart,
                *textureSet,
                uploadBuffers);
        }
    });

    ExecuteUpload(std::move(uploadBuffers), textureSet);
    RegisterTextureSet(textureSet);
    return TextureSetHandle{textureSet};
}

std::variant<TextureSetHandle, std::string> TextureManager::Impl::AppendTexture(
    const TextureSetHandle& textureSet,
    const std::filesystem::path& path)
{
    RequireOwnerThread();
    if (!initialized_ || device_ == nullptr || commandQueue_ == nullptr)
    {
        throw std::logic_error(
            "TextureManager must be initialized before appending images.");
    }
    if (textureSet == nullptr || path.empty())
    {
        throw std::invalid_argument(
            "Appending a texture requires an existing set and path.");
    }
    const auto mutableSet = RequireOwnedTextureSet(textureSet);
    if (mutableSet->Size() >= MaxTexturesPerSet)
    {
        throw std::length_error(
            "A texture descriptor table cannot contain more than 64 images.");
    }

    // Decode before opening the upload list so invalid user assets cannot
    // leave the reusable allocator in a recording state.
    DecodeResult decoded = TakePreparedImage(path);
    if (std::string* const failure = std::get_if<std::string>(&decoded))
        return std::move(*failure);
    const DecodedImage& decodedImage = std::get<DecodedImage>(decoded);
    std::vector<ComPtr<ID3D12Resource>> uploadBuffers;
    uploadBuffers.reserve(1);
    RecordUploadCommands("Close appended texture upload command list", [&]
    {
        RecordTextureUpload(
            View(decodedImage),
            mutableSet->Size(),
            mutableSet->cpuDescriptorStart,
            *mutableSet,
            uploadBuffers);
    });

    ExecuteUpload(std::move(uploadBuffers), textureSet);
    return textureSet;
}

TextureSetHandle TextureManager::Impl::UploadPixels(
    const TextureSetHandle& textureSet,
    const std::optional<std::size_t> replacedIndex,
    const std::uint32_t width,
    const std::uint32_t height,
    const std::span<const std::uint8_t> rgba8)
{
    RequireOwnerThread();
    if (!initialized_ || device_ == nullptr || commandQueue_ == nullptr)
    {
        throw std::logic_error(
            "TextureManager must be initialized before uploading pixels.");
    }
    const std::uint64_t byteCount = static_cast<std::uint64_t>(width) * height * 4;
    if (width == 0 || height == 0 || rgba8.size() != byteCount)
    {
        throw std::invalid_argument(
            "A pixel texture needs a positive size and exactly width * height * 4 RGBA8 bytes.");
    }
    // The caller's pixels are copied once, straight into the upload buffer.
    return UploadImage(textureSet, replacedIndex, PixelView{width, height, std::as_bytes(rgba8)});
}

std::optional<std::string> TextureManager::Impl::ReplaceTexture(
    const TextureSetHandle& textureSet,
    const std::size_t index,
    const std::filesystem::path& path)
{
    RequireOwnerThread();
    if (!initialized_ || device_ == nullptr || commandQueue_ == nullptr)
    {
        throw std::logic_error(
            "TextureManager must be initialized before replacing a texture.");
    }
    if (textureSet == nullptr || path.empty())
    {
        throw std::invalid_argument(
            "Replacing a texture requires an existing set and path.");
    }
    // Decode first, as for appended files, so a bad file leaves the slot and the upload list untouched.
    DecodeResult decoded = TakePreparedImage(path);
    if (std::string* const failure = std::get_if<std::string>(&decoded))
        return std::move(*failure);
    static_cast<void>(UploadImage(textureSet, index, View(std::get<DecodedImage>(decoded))));
    return std::nullopt;
}

TextureSetHandle TextureManager::Impl::UploadImage(
    const TextureSetHandle& textureSet,
    const std::optional<std::size_t> replacedIndex,
    const PixelView& image)
{
    // A null set starts a new descriptor block; otherwise the slot is the next one or the replaced one.
    std::shared_ptr<D3D12TextureSet> target;
    D3D12_CPU_DESCRIPTOR_HANDLE blockStart{};
    std::size_t index = 0;
    if (textureSet == nullptr)
    {
        target = std::make_shared<D3D12TextureSet>();
        blockStart = InitializeDescriptorBlock(*target);
    }
    else
    {
        target = RequireOwnedTextureSet(textureSet);
        blockStart = target->cpuDescriptorStart;
        index = replacedIndex.value_or(target->Size());
        if (replacedIndex && *replacedIndex >= target->Size())
            throw std::out_of_range("The replaced texture slot does not exist.");
        if (index >= MaxTexturesPerSet)
            throw std::length_error("A texture descriptor table cannot contain more than 64 images.");
    }

    std::vector<ComPtr<ID3D12Resource>> uploadBuffers;
    uploadBuffers.reserve(1);
    RecordUploadCommands("Close pixel texture upload command list",
                         [&] { RecordTextureUpload(image, index, blockStart, *target, uploadBuffers); });

    TextureSetHandle handle = target;
    ExecuteUpload(std::move(uploadBuffers), handle);
    if (textureSet == nullptr)
        RegisterTextureSet(target);
    return handle;
}

RenderTargetTextureHandle TextureManager::Impl::CreateRenderTargetTexture(
    const std::uint32_t width,
    const std::uint32_t height)
{
    RequireOwnerThread();
    const bool ready = initialized_ && device_ != nullptr;
    if (!ready || width == 0 || height == 0)
    {
        throw std::invalid_argument(
            "A render-target texture requires an initialized manager "
            "and a positive size.");
    }
    auto target = std::make_shared<D3D12RenderTargetTexture>();
    auto textureSet = std::make_shared<D3D12TextureSet>();
    const D3D12_CPU_DESCRIPTOR_HANDLE descriptorBlock =
        InitializeRenderTargetDescriptor(*textureSet);

    D3D12_RESOURCE_DESC description = TextureDescription(width, height);
    description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    D3D12Detail::ThrowIfFailed(
        device_->CreateCommittedResource(
            &defaultHeap,
            D3D12_HEAP_FLAG_NONE,
            &description,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            &clearValue,
            IID_PPV_ARGS(target->resource.ReleaseAndGetAddressOf())),
        "Create render-target texture");
    D3D12Detail::SetDebugName(*target->resource.Get(), L"Canvas render target");

    D3D12_SHADER_RESOURCE_VIEW_DESC shaderView{};
    shaderView.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    shaderView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    shaderView.Shader4ComponentMapping =
        D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    shaderView.Texture2D.MipLevels = 1;
    device_->CreateShaderResourceView(
        target->resource.Get(),
        &shaderView,
        descriptorBlock);

    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDescription{};
    rtvHeapDescription.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHeapDescription.NumDescriptors = 1;
    D3D12Detail::ThrowIfFailed(
        device_->CreateDescriptorHeap(
            &rtvHeapDescription,
            IID_PPV_ARGS(target->rtvHeap.ReleaseAndGetAddressOf())),
        "Create render-target texture RTV heap");
    D3D12Detail::SetDebugName(*target->rtvHeap.Get(), L"Canvas render target view");
    target->rtv =
        target->rtvHeap->GetCPUDescriptorHandleForHeapStart();
    device_->CreateRenderTargetView(
        target->resource.Get(),
        nullptr,
        target->rtv);

    textureSet->Append({width, height}, target->resource);
    target->textures = textureSet;
    target->width = width;
    target->height = height;
    RegisterTextureSet(textureSet);
    return target;
}

void TextureManager::Impl::ValidateTextureSetRequest(
    const std::span<const std::filesystem::path> paths) const
{
    if (!initialized_ || device_ == nullptr || commandQueue_ == nullptr)
    {
        throw std::logic_error(
            "TextureManager must be initialized before loading images.");
    }
    if (paths.empty() || paths.size() > MaxTexturesPerSet)
    {
        throw std::invalid_argument(
            "A texture set must contain between 1 and 64 images.");
    }
}

TextureManager::Impl::DecodeResult TextureManager::Impl::DecodeImage(
    const std::filesystem::path& path)
{
    // Creating WIC objects does not depend on the file, so it still throws. Every step that reads the file returns
    // its failure, with the text ThrowIfFailed would report.
    ComPtr<IWICImagingFactory> factory;
    D3D12Detail::ThrowIfFailed(
        CoCreateInstance(
            CLSID_WICImagingFactory2,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(factory.ReleaseAndGetAddressOf())),
        "Create WIC imaging factory");

    ComPtr<IWICBitmapDecoder> decoder;
    if (const HRESULT opened = factory->CreateDecoderFromFilename(
            path.c_str(),
            nullptr,
            GENERIC_READ,
            WICDecodeMetadataCacheOnLoad,
            decoder.ReleaseAndGetAddressOf());
        FAILED(opened))
    {
        return D3D12Detail::FailureMessage(opened, "Open texture image");
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (const HRESULT read = decoder->GetFrame(0, frame.ReleaseAndGetAddressOf()); FAILED(read))
        return D3D12Detail::FailureMessage(read, "Read texture frame");

    UINT sourceWidth = 0;
    UINT sourceHeight = 0;
    if (const HRESULT measured = frame->GetSize(&sourceWidth, &sourceHeight); FAILED(measured))
        return D3D12Detail::FailureMessage(measured, "Read texture dimensions");
    if (sourceWidth == 0 || sourceHeight == 0)
    {
        return std::string("The texture dimensions are empty.");
    }

    // The size is known before any pixel is decoded. An image larger than a D3D12 texture side or the pixel
    // budget is scaled down, keeping its aspect ratio, while WIC decodes it: the full-size pixels are never held.
    const DecodedImageSize size = FitDecodedImage(sourceWidth, sourceHeight);
    const UINT width = size.width;
    const UINT height = size.height;
    ComPtr<IWICBitmapSource> source = frame;
    if (width != sourceWidth || height != sourceHeight)
    {
        ComPtr<IWICBitmapScaler> scaler;
        D3D12Detail::ThrowIfFailed(factory->CreateBitmapScaler(scaler.ReleaseAndGetAddressOf()),
                                   "Create WIC bitmap scaler");
        if (const HRESULT scaled = scaler->Initialize(frame.Get(), width, height, WICBitmapInterpolationModeFant);
            FAILED(scaled))
        {
            return D3D12Detail::FailureMessage(scaled, "Scale texture image");
        }
        source = scaler;
    }

    ComPtr<IWICFormatConverter> converter;
    D3D12Detail::ThrowIfFailed(
        factory->CreateFormatConverter(
            converter.ReleaseAndGetAddressOf()),
        "Create WIC format converter");
    if (const HRESULT converted = converter->Initialize(
            source.Get(),
            GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom);
        FAILED(converted))
    {
        return D3D12Detail::FailureMessage(converted, "Convert texture to RGBA8");
    }

    const UINT stride = width * 4;
    const std::uint64_t pixelByteCount =
        static_cast<std::uint64_t>(stride) * height;
    if (pixelByteCount > std::numeric_limits<UINT>::max() ||
        pixelByteCount > std::numeric_limits<std::size_t>::max())
    {
        return std::string("The decoded texture exceeds WIC buffer limits.");
    }

    // The file's pixels go to the front of one buffer that also holds its smaller levels.
    DecodedImage image{};
    image.width = width;
    image.height = height;
    image.levels = MipLevelsOf(width, height);
    image.pixels.resize(MipChainBytes(image.levels));
    if (const HRESULT copied = converter->CopyPixels(
            nullptr,
            stride,
            static_cast<UINT>(pixelByteCount),
            reinterpret_cast<BYTE*>(image.pixels.data()));
        FAILED(copied))
    {
        return D3D12Detail::FailureMessage(copied, "Copy decoded texture pixels");
    }
    if (!FillMipChain(image.pixels, image.levels))
        return std::string("The decoded texture's mip chain does not fit its buffer.");
    return image;
}

void TextureManager::Impl::BeginUploadCommands()
{
    CollectCompletedUploads();
    if (!uploadAllocator_)
    {
        D3D12Detail::ThrowIfFailed(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                      IID_PPV_ARGS(uploadAllocator_.ReleaseAndGetAddressOf())),
                      "Create texture upload allocator");
        D3D12Detail::SetDebugName(*uploadAllocator_.Get(), L"Texture upload allocator");
        D3D12Detail::ThrowIfFailed(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, uploadAllocator_.Get(), nullptr,
                                                 IID_PPV_ARGS(uploadCommandList_.ReleaseAndGetAddressOf())),
                      "Create texture upload list");
        // Named for the device-removed data, which lists command lists by name.
        static_cast<void>(uploadCommandList_->SetName(L"Texture upload"));
    }
    else
    {
        D3D12Detail::ThrowIfFailed(uploadAllocator_->Reset(), "Reset texture upload allocator");
        D3D12Detail::ThrowIfFailed(uploadCommandList_->Reset(uploadAllocator_.Get(), nullptr), "Reset texture upload list");
    }
}

void TextureManager::Impl::AssignDescriptors(
    D3D12TextureSet& textureSet, std::shared_ptr<const void> lease, const std::uint32_t offset)
{
    textureSet.descriptorAllocation = std::move(lease);
    textureSet.cpuDescriptorStart = OffsetCpuDescriptor(
        descriptorHeap_->GetCPUDescriptorHandleForHeapStart(), offset, descriptorSize_);
    textureSet.gpuDescriptorStart = OffsetGpuDescriptor(
        descriptorHeap_->GetGPUDescriptorHandleForHeapStart(), offset, descriptorSize_);
}

D3D12_CPU_DESCRIPTOR_HANDLE TextureManager::Impl::InitializeDescriptorBlock(
    TextureSet& textureSet)
{
    CollectCompletedUploads();
    D3D12TextureSet& concreteSet = RequireTextureSet(textureSet);
    auto allocation = descriptorBlocks_->Acquire(descriptorBlocks_);
    const std::uint32_t offset = allocation->offset;
    AssignDescriptors(concreteSet, std::move(allocation), offset);
    const D3D12_CPU_DESCRIPTOR_HANDLE cpuBlockStart = concreteSet.cpuDescriptorStart;

    // Fill the fixed-size shader array with safe null SRVs first. Valid
    // images overwrite only the descriptors they use.
    for (std::uint32_t index = 0; index < MaxTexturesPerSet; ++index)
        WriteNullShaderView(*device_, OffsetCpuDescriptor(cpuBlockStart, index, descriptorSize_));
    return cpuBlockStart;
}

D3D12_CPU_DESCRIPTOR_HANDLE TextureManager::Impl::InitializeRenderTargetDescriptor(
    TextureSet& textureSet)
{
    CollectCompletedUploads();
    auto single = descriptorBlocks_->AcquireSingle(descriptorBlocks_);
    if (single == nullptr)
        return InitializeDescriptorBlock(textureSet);
    D3D12TextureSet& concreteSet = RequireTextureSet(textureSet);
    const std::uint32_t offset = single->offset;
    // The slot already holds a null view (initialization or the previous lease release).
    AssignDescriptors(concreteSet, std::move(single), offset);
    return concreteSet.cpuDescriptorStart;
}

TextureDescriptorUsage TextureManager::Impl::DescriptorUsage() const noexcept
{
    return descriptorBlocks_ ? descriptorBlocks_->Usage() : TextureDescriptorUsage{};
}

void TextureManager::Impl::RecordTextureUpload(
    const PixelView& image,
    const std::size_t descriptorIndex,
    const D3D12_CPU_DESCRIPTOR_HANDLE descriptorBlockStart,
    TextureSet& textureSet,
    std::vector<ComPtr<ID3D12Resource>>& uploadBuffers)
{
    const D3D12_RESOURCE_DESC textureDescription =
        TextureDescription(image.width, image.height, image.MipCount());
    ComPtr<ID3D12Resource> texture = CreateImageTexture(textureDescription);
    FilledUpload upload = CreateFilledUpload(image, textureDescription);
    RecordCopyToTexture(upload, *texture.Get());
    // The descriptor overwrites one null entry in this TextureSet's fixed
    // 64-slot SRV block; differently sized Texture2D resources stay
    // independent.
    WriteShaderView(*texture.Get(), OffsetCpuDescriptor(
        descriptorBlockStart,
        static_cast<std::uint32_t>(descriptorIndex),
        descriptorSize_));

    // A slot below the set's size is a replacement; the slot at its end is an append.
    auto& target = RequireTextureSet(textureSet);
    D3D12Detail::RecordFrameNote(frameDraws_, descriptorIndex < target.Size()
            ? "image texture replaced (slot in its block, width and height)"
            : "image texture added (slot in its block, width and height)",
        descriptorIndex, (static_cast<std::uint64_t>(image.width) << 32) | image.height);
    // The replaced texture leaves with this upload: its fence is signalled on the render queue after every
    // frame submitted so far, so no queued draw can still read it. Counting frames is the caller's first
    // guard (Visual2D retires the slot through the frame ring); this one does not depend on that count.
    const TextureInfo info{image.width, image.height, image.MipCount()};
    if (descriptorIndex < target.Size())
        uploadBuffers.push_back(target.Replace(descriptorIndex, info, std::move(texture)));
    else
        target.Append(info, std::move(texture));
    uploadBuffers.push_back(std::move(upload.buffer));
}

// The default-heap destination, in the copy-destination state.
ComPtr<ID3D12Resource> TextureManager::Impl::CreateImageTexture(const D3D12_RESOURCE_DESC& description) const
{
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ComPtr<ID3D12Resource> texture;
    D3D12Detail::ThrowIfFailed(
        device_->CreateCommittedResource(
            &defaultHeap,
            D3D12_HEAP_FLAG_NONE,
            &description,
            D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr,
            IID_PPV_ARGS(texture.ReleaseAndGetAddressOf())),
        "Create GPU texture");
    D3D12Detail::SetDebugName(*texture.Get(), L"Image texture");
    return texture;
}

// Queries the exact upload footprint each level's row alignment needs, then copies each level's tightly packed RGBA
// rows into it without changing their dimensions.
TextureManager::Impl::FilledUpload TextureManager::Impl::CreateFilledUpload(
    const PixelView& image, const D3D12_RESOURCE_DESC& textureDescription) const
{
    FilledUpload upload;
    const UINT levelCount = image.MipCount();
    upload.footprints.resize(levelCount);
    std::vector<UINT> rowCounts(levelCount);
    UINT64 uploadByteCount = 0;
    device_->GetCopyableFootprints(
        &textureDescription,
        0,
        levelCount,
        0,
        upload.footprints.data(),
        rowCounts.data(),
        nullptr,
        &uploadByteCount);

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    const D3D12_RESOURCE_DESC uploadDescription =
        BufferDescription(uploadByteCount);
    D3D12Detail::ThrowIfFailed(
        device_->CreateCommittedResource(
            &uploadHeap,
            D3D12_HEAP_FLAG_NONE,
            &uploadDescription,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr,
            IID_PPV_ARGS(upload.buffer.ReleaseAndGetAddressOf())),
        "Create texture upload buffer");
    D3D12Detail::SetDebugName(*upload.buffer.Get(), L"Image upload buffer");

    {
        const D3D12_RANGE noReadRange{0, 0};
        const D3D12Detail::ScopedMap mappedPixels(*upload.buffer.Get(), &noReadRange, true);
        D3D12Detail::ThrowIfFailed(mappedPixels.Result(), "Map texture upload buffer");
        for (UINT level = 0; level < levelCount; ++level)
        {
            // A pixel image is its one level at the front of its pixels.
            const std::uint32_t width = image.levels.empty() ? image.width : image.levels[level].width;
            const std::size_t start = image.levels.empty() ? 0 : image.levels[level].offset;
            const std::size_t sourceStride = static_cast<std::size_t>(width) * 4;
            const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint = upload.footprints[level];
            for (UINT row = 0; row < rowCounts[level]; ++row)
            {
                std::memcpy(
                    mappedPixels.Data() + footprint.Offset + static_cast<std::size_t>(row) * footprint.Footprint.RowPitch,
                    image.pixels.data() + start + static_cast<std::size_t>(row) * sourceStride,
                    sourceStride);
            }
        }
    }
    return upload;
}

// Records a copy per level and one transition of them all, so the texture is shader-readable when the upload fence
// completes.
void TextureManager::Impl::RecordCopyToTexture(const FilledUpload& upload, ID3D12Resource& texture)
{
    for (std::size_t level = 0; level < upload.footprints.size(); ++level)
    {
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = upload.buffer.Get();
        source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint = upload.footprints[level];
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = &texture;
        destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        destination.SubresourceIndex = static_cast<UINT>(level);
        uploadCommandList_->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    }

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = &texture;
    barrier.Transition.Subresource =
        D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    uploadCommandList_->ResourceBarrier(1, &barrier);
}

void TextureManager::Impl::WriteShaderView(ID3D12Resource& texture, const D3D12_CPU_DESCRIPTOR_HANDLE descriptor) const
{
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping =
        D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    // Every level the texture has (one for pixel images, a file's whole chain).
    view.Texture2D.MipLevels = std::numeric_limits<UINT>::max();
    device_->CreateShaderResourceView(
        &texture,
        &view,
        descriptor);
}

void TextureManager::Impl::CollectCompletedUploads()
{
    RequireOwnerThread();
    if (!uploadFence_)
        return;
    std::uint64_t released = 0;
    while (!pendingUploads_.empty() && pendingUploads_.front().fence &&
           uploadFence_->GetCompletedValue() >= *pendingUploads_.front().fence)
    {
        pendingUploads_.pop_front();
        ++released;
    }
    if (released != 0)
        D3D12Detail::RecordFrameNote(frameDraws_, "finished texture uploads released (count, 0)", released);
}

void TextureManager::Impl::ExecuteUpload(std::vector<ComPtr<ID3D12Resource>> buffers, TextureSetHandle target)
{
    const auto fenceValue = nextUploadFenceValue_++;
    pendingUploads_.push_back(
        {fenceValue, uploadAllocator_, uploadCommandList_, std::move(buffers), std::move(target)});
    ID3D12CommandList *commands[]{uploadCommandList_.Get()};
    commandQueue_->ExecuteCommandLists(1, commands);
    const auto signalResult = commandQueue_->Signal(uploadFence_.Get(), fenceValue);
    // The pending upload keeps the allocator and list until its fence (PendingUpload).
    uploadAllocator_.Reset();
    uploadCommandList_.Reset();
    if (FAILED(signalResult))
        pendingUploads_.back().fence.reset();
    D3D12Detail::ThrowIfFailed(signalResult, "Signal texture upload fence");
}

ID3D12DescriptorHeap* TextureManager::Impl::DescriptorHeap() const noexcept
{
    return descriptorHeap_.Get();
}

D3D12_GPU_DESCRIPTOR_HANDLE TextureManager::Impl::GpuDescriptorStart(
    const TextureSetHandle& textureSet) const
{
    RequireOwnerThread();
    if (!initialized_ || textureSet == nullptr)
    {
        throw std::invalid_argument(
            "A GPU descriptor table requires an initialized manager and texture set.");
    }
    return RequireOwnedTextureSet(textureSet)->gpuDescriptorStart;
}

TextureDescriptorBlock TextureManager::Impl::AcquireDescriptorBlock()
{
    RequireOwnerThread();
    if (!initialized_)
        throw std::logic_error("A descriptor block requires an initialized texture manager.");
    auto lease = descriptorBlocks_->Acquire(descriptorBlocks_);
    const std::uint32_t offset = lease->offset;
    return {std::move(lease),
        OffsetCpuDescriptor(descriptorHeap_->GetCPUDescriptorHandleForHeapStart(), offset, descriptorSize_),
        OffsetGpuDescriptor(descriptorHeap_->GetGPUDescriptorHandleForHeapStart(), offset, descriptorSize_)};
}

void TextureManager::Impl::BeginRenderTargetPass(
    ID3D12GraphicsCommandList& commandList,
    const RenderTargetTextureHandle& target,
    const Float4& clearColor)
{
    RequireOwnerThread();
    if (!initialized_ || target == nullptr)
    {
        throw std::invalid_argument(
            "Beginning a texture pass requires an initialized manager and target.");
    }
    D3D12RenderTargetTexture& concreteTarget =
        RequireRenderTarget(target);
    static_cast<void>(RequireOwnedTextureSet(concreteTarget.textures));

    if (concreteTarget.state != D3D12_RESOURCE_STATE_RENDER_TARGET)
    {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = concreteTarget.resource.Get();
        barrier.Transition.Subresource =
            D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = concreteTarget.state;
        barrier.Transition.StateAfter =
            D3D12_RESOURCE_STATE_RENDER_TARGET;
        commandList.ResourceBarrier(1, &barrier);
        concreteTarget.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }

    const D3D12_VIEWPORT viewport{
        0.0F,
        0.0F,
        static_cast<float>(concreteTarget.width),
        static_cast<float>(concreteTarget.height),
        0.0F,
        1.0F};
    const D3D12_RECT scissor{
        0,
        0,
        static_cast<LONG>(concreteTarget.width),
        static_cast<LONG>(concreteTarget.height)};
    commandList.RSSetViewports(1, &viewport);
    commandList.RSSetScissorRects(1, &scissor);
    commandList.OMSetRenderTargets(
        1,
        &concreteTarget.rtv,
        FALSE,
        nullptr);
    const float color[]{
        clearColor.x,
        clearColor.y,
        clearColor.z,
        clearColor.w};
    commandList.ClearRenderTargetView(
        concreteTarget.rtv, color, 0, nullptr);
}

void TextureManager::Impl::EndRenderTargetPass(
    ID3D12GraphicsCommandList& commandList,
    const RenderTargetTextureHandle& target)
{
    RequireOwnerThread();
    if (!initialized_ || target == nullptr)
    {
        throw std::invalid_argument(
            "Ending a texture pass requires an initialized manager and target.");
    }
    D3D12RenderTargetTexture& concreteTarget =
        RequireRenderTarget(target);
    static_cast<void>(RequireOwnedTextureSet(concreteTarget.textures));
    if (concreteTarget.state ==
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
    {
        return;
    }

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = concreteTarget.resource.Get();
    barrier.Transition.Subresource =
        D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = concreteTarget.state;
    barrier.Transition.StateAfter =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    commandList.ResourceBarrier(1, &barrier);
    concreteTarget.state =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
}

TextureManager::TextureManager()
    : implementation_(std::make_unique<Impl>())
{
}
TextureManager::~TextureManager() = default;

void TextureManager::ReleasePreparedImages(const std::span<const std::filesystem::path> paths)
{
    implementation_->ReleasePreparedImages(paths);
}

ImagePreparationStatus TextureManager::PrepareImages(
    const std::span<const std::filesystem::path> paths)
{
    return implementation_->PrepareImages(paths);
}

std::variant<TextureSetHandle, std::string> TextureManager::TryLoadTextureSet(
    const std::span<const std::filesystem::path> paths)
{
    return implementation_->LoadTextureSet(paths);
}

std::variant<TextureSetHandle, std::string> TextureManager::TryAppendTexture(
    const TextureSetHandle& textureSet, const std::filesystem::path& path)
{
    return implementation_->AppendTexture(textureSet, path);
}

TextureSetHandle TextureManager::CreateTextureSet(
    const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
{
    return implementation_->UploadPixels({}, std::nullopt, width, height, rgba8);
}

TextureSetHandle TextureManager::AppendTexture(const TextureSetHandle& textureSet,
    const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
{
    if (textureSet == nullptr)
        throw std::invalid_argument("Appending a texture requires an existing set.");
    return implementation_->UploadPixels(textureSet, std::nullopt, width, height, rgba8);
}

void TextureManager::ReplaceTexture(const TextureSetHandle& textureSet, const std::size_t index,
    const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
{
    if (textureSet == nullptr)
        throw std::invalid_argument("Replacing a texture requires an existing set.");
    static_cast<void>(implementation_->UploadPixels(textureSet, index, width, height, rgba8));
}

std::optional<std::string> TextureManager::TryReplaceTexture(const TextureSetHandle& textureSet,
    const std::size_t index, const std::filesystem::path& path)
{
    return implementation_->ReplaceTexture(textureSet, index, path);
}

RenderTargetTextureHandle TextureManager::CreateRenderTargetTexture(
    const std::uint32_t width, const std::uint32_t height)
{
    return implementation_->CreateRenderTargetTexture(width, height);
}

void TextureRenderingBackend::Initialize(TextureManager& textures,
    ID3D12Device& device, ID3D12CommandQueue& commandQueue, D3D12Detail::FrameDrawRecorder* const frameDraws)
{
    textures.implementation_->Initialize(device, commandQueue, frameDraws);
}

void TextureRenderingBackend::Shutdown(TextureManager& textures) noexcept
{
    textures.implementation_->Shutdown();
}

void TextureRenderingBackend::CollectCompletedUploads(TextureManager& textures)
{
    textures.implementation_->CollectCompletedUploads();
}

ID3D12DescriptorHeap* TextureRenderingBackend::DescriptorHeap(
    const TextureManager& textures) noexcept
{
    return textures.implementation_->DescriptorHeap();
}

D3D12_GPU_DESCRIPTOR_HANDLE TextureRenderingBackend::GpuDescriptorStart(
    const TextureManager& textures, const TextureSetHandle& textureSet)
{
    return textures.implementation_->GpuDescriptorStart(textureSet);
}

TextureDescriptorBlock TextureRenderingBackend::AcquireDescriptorBlock(TextureManager& textures)
{
    return textures.implementation_->AcquireDescriptorBlock();
}

TextureDescriptorUsage TextureManager::DescriptorUsage() const noexcept
{
    return implementation_->DescriptorUsage();
}

void TextureRenderingBackend::BeginRenderTargetPass(TextureManager& textures,
    ID3D12GraphicsCommandList& commands, const RenderTargetTextureHandle& target,
    const Float4& clearColor)
{
    textures.implementation_->BeginRenderTargetPass(commands, target, clearColor);
}

void TextureRenderingBackend::EndRenderTargetPass(TextureManager& textures,
    ID3D12GraphicsCommandList& commands, const RenderTargetTextureHandle& target)
{
    textures.implementation_->EndRenderTargetPass(commands, target);
}

} // namespace PhantomCore

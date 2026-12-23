#include "Texture/TextureManager.h"
#include "Contract/ContractFailure.h"
#include "System/ScopeGuard.h"
#include <atomic>
#include <unordered_map>
#include "Texture/D3D12TextureRendering.h"
#include "Texture/ImageFileDecoding.h"
#include "Texture/TextureUploadQueue.h"
#include "Renderer/D3D12Error.h"
#include "Renderer/FrameDrawRecord.h"
#include "Renderer/D3D12ResourceDescriptions.h"
#include "Rendering/ImageFit.h"
#include "Rendering/ImageMipChain.h"

#include <Windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <array>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>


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
    // The reason a new texture set is not made while every block is taken (an expected failure: the run holds that
    // many sets). Releasing a set gives its block back once no recorded frame reads it.
    constexpr std::string_view NoFreeBlockReason = "The texture descriptor heap has no free block.";
    // The reason a render target is not made while its own descriptors and every block are taken (expected in the
    // same way: the run holds that many targets and sets).
    constexpr std::string_view NoRenderTargetDescriptorReason =
        "The texture descriptor heap has no free render-target descriptor.";

    // The requests of the path forms of the API: each file at its own size.
    [[nodiscard]] std::vector<ImageRequest> RequestsAtFileSize(const std::span<const std::filesystem::path> paths)
    {
        std::vector<ImageRequest> requests;
        requests.reserve(paths.size());
        for (const auto& path : paths)
            requests.push_back({path, {}});
        return requests;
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

        // Gives a slot the info of the texture it waits for (ReserveTexture). The texture it holds stays until that
        // one replaces it.
        void Expect(const std::size_t index, const TextureInfo info)
        {
            ReplaceInfo(index, info);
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
            FailContract(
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
            FailContract(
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
            FailContract(
                "The render target was not created by this D3D12 backend.");
        }
        return *concrete;
    }

}

struct TextureManager::Impl final
{
    using DecodedImage = D3D12Detail::DecodedImage;
    using DecodeResult = D3D12Detail::DecodeResult;
    // Tightly packed RGBA8 rows, top row first, borrowed for one upload: one level (pixel images), or a file's chain
    // whose levels say where each starts.
    struct PixelView final
    {
        std::uint32_t width{};
        std::uint32_t height{};
        std::span<const std::byte> pixels;
        std::span<const MipLevel> levels;
        bool reduced{};
        std::optional<ImageFileStamp> stamp;
        [[nodiscard]] std::uint16_t MipCount() const noexcept
        {
            return static_cast<std::uint16_t>(levels.empty() ? 1 : levels.size());
        }
    };
    [[nodiscard]] static PixelView View(const DecodedImage& image) noexcept
    {
        return {image.width, image.height, image.pixels, image.levels, image.reduced, image.stamp};
    }
    // Room in the open upload batch that holds each level's rows at the texture's copy footprint for that level.
    struct FilledUpload final
    {
        ID3D12Resource* buffer{}; // Borrowed from the batch (TextureUploadQueue::Space).
        std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, D3D12_REQ_MIP_LEVELS> footprints{};
        UINT levelCount{};
    };

    Impl() = default;
    ~Impl();

    void Initialize(
        ID3D12Device& device,
        ID3D12CommandQueue& commandQueue,
        D3D12Detail::FrameDrawRecorder* frameDraws);
    void Shutdown() noexcept;
    void CollectCompletedUploads();
    void SubmitUploads();

    [[nodiscard]] std::variant<TextureSetHandle, std::string> LoadTextureSet(
        std::span<const ImageRequest> requests);
    // Adds one independently sized texture to an existing descriptor
    // table without allocating another 64-entry block. The returned
    // handle aliases the same TextureSet and remains valid for materials
    // that already reference it.
    [[nodiscard]] std::variant<TextureSetHandle, std::string> AppendTexture(
        const TextureSetHandle& textureSet,
        const ImageRequest& request);
    [[nodiscard]] std::variant<RenderTargetTextureHandle, std::string> CreateRenderTargetTexture(
        std::uint32_t width,
        std::uint32_t height);
    // Uploads RGBA8 pixels into a new set, the next slot of a set, or an existing slot.
    [[nodiscard]] std::variant<TextureSetHandle, std::string> UploadPixels(
        const TextureSetHandle& textureSet,
        std::optional<std::size_t> replacedIndex,
        std::uint32_t width,
        std::uint32_t height,
        std::span<const std::uint8_t> rgba8);
    // Decodes an image file into an existing slot.
    [[nodiscard]] std::optional<std::string> ReplaceTexture(
        const TextureSetHandle& textureSet,
        std::size_t index,
        const ImageRequest& request);
    // A slot that waits for its texture (TextureRenderingBackend::ReserveTexture) and the upload that fills it.
    [[nodiscard]] std::variant<TextureSetHandle, std::string> ReserveTexture(
        const TextureSetHandle& textureSet,
        std::optional<std::size_t> index,
        const TextureInfo& info);
    [[nodiscard]] std::optional<std::string> FillTexture(
        const TextureSetHandle& textureSet,
        std::size_t index,
        const DecodedImage& image);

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

    void ValidateTextureSetRequest(std::size_t imageCount) const;
    // The first descriptor of a new block for textureSet, or none while every block is taken.
    [[nodiscard]] std::optional<D3D12_CPU_DESCRIPTOR_HANDLE>
        InitializeDescriptorBlock(TextureSet& textureSet);
    // One descriptor of the render-target region, or a whole block when that region is full; none while both are.
    [[nodiscard]] std::optional<D3D12_CPU_DESCRIPTOR_HANDLE>
        InitializeRenderTargetDescriptor(TextureSet& textureSet);
    void AssignDescriptors(D3D12TextureSet& textureSet, std::shared_ptr<const void> lease, std::uint32_t offset);
    // Copies image into the slot of textureSet with the open upload batch; the renderer submits it before the next
    // frame's draws. A failure leaves the set and the batch as they were. The first form makes the texture and
    // throws when the device cannot; the second takes one already made.
    void RecordTextureUpload(const PixelView& image, std::size_t descriptorIndex,
        const std::shared_ptr<D3D12TextureSet>& textureSet);
    void RecordTextureUpload(const PixelView& image, Microsoft::WRL::ComPtr<ID3D12Resource> texture,
        std::size_t descriptorIndex, const std::shared_ptr<D3D12TextureSet>& textureSet);
    // The steps of RecordTextureUpload, in its order. A texture the device cannot make (no video memory for a
    // large image) is a reason from the Try form and an exception from the other; a lost device always throws.
    [[nodiscard]] std::variant<Microsoft::WRL::ComPtr<ID3D12Resource>, std::string> TryCreateImageTexture(
        const D3D12_RESOURCE_DESC& description) const;
    [[nodiscard]] Microsoft::WRL::ComPtr<ID3D12Resource> CreateImageTexture(
        const D3D12_RESOURCE_DESC& description) const;
    [[nodiscard]] FilledUpload FillUpload(const PixelView& image, const D3D12_RESOURCE_DESC& textureDescription);
    void RecordCopyToTexture(const FilledUpload& upload, ID3D12Resource& texture);
    void WriteShaderView(ID3D12Resource& texture, D3D12_CPU_DESCRIPTOR_HANDLE descriptor) const;
    // Uploads pixels into a new set (null), the next slot of a set, or the replaced slot. Only a new set can fail,
    // with NoFreeBlockReason.
    [[nodiscard]] std::variant<TextureSetHandle, std::string> UploadImage(
        const TextureSetHandle& textureSet,
        std::optional<std::size_t> replacedIndex,
        const PixelView& image);
    // Borrowed from D3D12Renderer, which owns the device and queue and releases this manager (through its
    // MeshRenderSystem) before either of them; Shutdown clears both.
    ID3D12Device* device_{};
    ID3D12CommandQueue* commandQueue_{}; // Borrowed, as device_.
    // Lent by the renderer, which outlives this manager.
    D3D12Detail::FrameDrawRecorder* frameDraws_{};
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptorHeap_;
    D3D12Detail::TextureUploadQueue uploads_;
    std::uint32_t descriptorSize_{};
    // Shared with every descriptor lease (DescriptorBlockPool::Lease), which may outlive this manager or be released on
    // another thread, and must still return its block to the heap generation it came from.
    std::shared_ptr<DescriptorBlockPool> descriptorBlocks_;
    bool initialized_{};
    std::atomic<DWORD> ownerThreadId_{};
    std::unordered_map<const TextureSet*, std::weak_ptr<D3D12TextureSet>> ownedTextureSets_;
};

struct TextureManager::Impl::DescriptorBlockPool final
{
    struct Lease final
    {
        // Shared with the manager and the other leases: the pool lives while any of its blocks is leased.
        std::shared_ptr<DescriptorBlockPool> pool;
        std::uint32_t offset{};
        bool single{};
        ~Lease()
        {
            const std::lock_guard lock(pool->mutex);
            if (!single)
            {
                pool->used[offset / MaxTexturesPerSet] = false;
                pool->blocksInUse.fetch_sub(1, std::memory_order_relaxed);
                return;
            }
            // The holders kept this lease until no recorded frame reads the view, so it can be cleared now. A
            // neighbouring render target table then reads a null view here, never a released texture.
            WriteNullShaderView(*pool->device.Get(), pool->CpuDescriptor(offset));
            pool->singleUsed[offset - SingleDescriptorStart] = false;
            pool->singlesInUse.fetch_sub(1, std::memory_order_relaxed);
        }
    };

    std::shared_ptr<Lease> Acquire(const std::shared_ptr<DescriptorBlockPool>& owner)
    {
        const std::lock_guard lock(mutex);
        const auto available = std::ranges::find(used, false);
        if (available == used.end())
            return nullptr;
        auto lease = std::make_shared<Lease>();
        lease->pool = owner;
        lease->offset = static_cast<std::uint32_t>(available - used.begin()) * MaxTexturesPerSet;
        *available = true;
        blocksInUse.fetch_add(1, std::memory_order_relaxed);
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
        singlesInUse.fetch_add(1, std::memory_order_relaxed);
        return lease;
    }

    [[nodiscard]] TextureDescriptorUsage Usage() const noexcept
    {
        TextureDescriptorUsage usage;
        usage.blocksInUse = blocksInUse.load(std::memory_order_relaxed);
        usage.blockCapacity = DescriptorBlockCount;
        usage.renderTargetDescriptorsInUse = singlesInUse.load(std::memory_order_relaxed);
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
    // Leases are taken and released on any thread under this lock.
    std::mutex mutex;
    std::array<bool, DescriptorBlockCount> used{};
    std::array<bool, SingleDescriptorCapacity> singleUsed{};
    // The counts of used and singleUsed, changed under the lock and read by Usage without it. The two are read one
    // after the other, so a lease taken or released between them can show in one count and not yet in the other:
    // fine for statistics and for Visual2D's reserve, while Acquire still finds a free block in used itself.
    std::atomic<std::uint32_t> blocksInUse{};
    std::atomic<std::uint32_t> singlesInUse{};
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
        FailContract("TextureSet index is out of range.");
    }
    return textureInfo_[index];
}

UvTransform TextureSet::MakeCoverUvTransform(
    const std::size_t index,
    const float targetAspectRatio) const
{
    if (targetAspectRatio <= 0.0F)
    {
        FailContract(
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

void TextureManager::Impl::RequireOwnerThread() const
{
    const auto owner = ownerThreadId_.load(std::memory_order_acquire);
    if (owner != 0 && owner != GetCurrentThreadId())
        FailContract("Texture operations require the renderer owner thread.");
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
        FailContract("The texture set does not belong to this texture manager generation.");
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
        FailContract(
            "TextureManager is already initialized.");
    }

    device_ = &device;
    commandQueue_ = &commandQueue;
    frameDraws_ = frameDraws;
    // A failure undoes the half-made initialization, then continues to the caller.
    ScopeGuard undoAfterFailure{[this]() noexcept { Shutdown(); }};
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

    uploads_.Initialize(device, commandQueue, frameDraws);

    initialized_ = true;
    ownerThreadId_.store(GetCurrentThreadId(), std::memory_order_release);
    undoAfterFailure.Dismiss();
}

void TextureManager::Impl::Shutdown() noexcept
{
    uploads_.Shutdown();
    descriptorHeap_.Reset();
    device_ = nullptr;
    commandQueue_ = nullptr;
    frameDraws_ = nullptr;
    descriptorSize_ = 0;
    descriptorBlocks_.reset();
    ownedTextureSets_.clear();
    initialized_ = false;
    ownerThreadId_.store(0, std::memory_order_release);
}

std::variant<TextureSetHandle, std::string> TextureManager::Impl::LoadTextureSet(
    const std::span<const ImageRequest> requests)
{
    RequireOwnerThread();
    ValidateTextureSetRequest(requests.size());

    // Decode first, so a bad file leaves the open upload batch untouched. The first file that does not decode
    // ends the request; the images after it are not taken.
    std::vector<DecodedImage> decodedImages;
    decodedImages.reserve(requests.size());
    for (const ImageRequest& request : requests)
    {
        DecodeResult decoded = D3D12Detail::DecodeImageFile(request.path, ImageFitStep(request.fit));
        if (std::string* const failure = std::get_if<std::string>(&decoded))
            return std::move(*failure);
        decodedImages.push_back(std::get<DecodedImage>(std::move(decoded)));
    }

    auto textureSet = std::make_shared<D3D12TextureSet>();
    textureSet->resources.reserve(decodedImages.size());
    if (!InitializeDescriptorBlock(*textureSet))
        return std::string(NoFreeBlockReason);
    for (std::size_t index = 0; index < decodedImages.size(); ++index)
        RecordTextureUpload(View(decodedImages[index]), index, textureSet);

    RegisterTextureSet(textureSet);
    return TextureSetHandle{textureSet};
}

std::variant<TextureSetHandle, std::string> TextureManager::Impl::AppendTexture(
    const TextureSetHandle& textureSet,
    const ImageRequest& request)
{
    RequireOwnerThread();
    if (!initialized_ || device_ == nullptr || commandQueue_ == nullptr)
    {
        FailContract(
            "TextureManager must be initialized before appending images.");
    }
    if (textureSet == nullptr || request.path.empty())
    {
        FailContract(
            "Appending a texture requires an existing set and path.");
    }
    const auto mutableSet = RequireOwnedTextureSet(textureSet);
    if (mutableSet->Size() >= MaxTexturesPerSet)
    {
        FailContract(
            "A texture descriptor table cannot contain more than 64 images.");
    }

    // Decode first, so a bad user file leaves the set and the open upload batch untouched.
    DecodeResult decoded = D3D12Detail::DecodeImageFile(request.path, ImageFitStep(request.fit));
    if (std::string* const failure = std::get_if<std::string>(&decoded))
        return std::move(*failure);
    RecordTextureUpload(View(std::get<DecodedImage>(decoded)), mutableSet->Size(), mutableSet);
    return textureSet;
}

std::variant<TextureSetHandle, std::string> TextureManager::Impl::UploadPixels(
    const TextureSetHandle& textureSet,
    const std::optional<std::size_t> replacedIndex,
    const std::uint32_t width,
    const std::uint32_t height,
    const std::span<const std::uint8_t> rgba8)
{
    RequireOwnerThread();
    if (!initialized_ || device_ == nullptr || commandQueue_ == nullptr)
    {
        FailContract(
            "TextureManager must be initialized before uploading pixels.");
    }
    const std::uint64_t byteCount = static_cast<std::uint64_t>(width) * height * 4;
    if (width == 0 || height == 0 || rgba8.size() != byteCount)
    {
        FailContract(
            "A pixel texture needs a positive size and exactly width * height * 4 RGBA8 bytes.");
    }
    // The caller's pixels are copied once, straight into the upload buffer.
    return UploadImage(textureSet, replacedIndex, PixelView{width, height, std::as_bytes(rgba8)});
}

std::optional<std::string> TextureManager::Impl::ReplaceTexture(
    const TextureSetHandle& textureSet,
    const std::size_t index,
    const ImageRequest& request)
{
    RequireOwnerThread();
    if (!initialized_ || device_ == nullptr || commandQueue_ == nullptr)
    {
        FailContract(
            "TextureManager must be initialized before replacing a texture.");
    }
    if (textureSet == nullptr || request.path.empty())
    {
        FailContract(
            "Replacing a texture requires an existing set and path.");
    }
    // Decode first, as for appended files, so a bad file leaves the slot and the open upload batch untouched.
    DecodeResult decoded = D3D12Detail::DecodeImageFile(request.path, ImageFitStep(request.fit));
    if (std::string* const failure = std::get_if<std::string>(&decoded))
        return std::move(*failure);
    // A slot of an existing set takes no block, so the upload cannot return a reason.
    static_cast<void>(UploadImage(textureSet, index, View(std::get<DecodedImage>(decoded))));
    return std::nullopt;
}

std::variant<TextureSetHandle, std::string> TextureManager::Impl::ReserveTexture(
    const TextureSetHandle& textureSet,
    const std::optional<std::size_t> index,
    const TextureInfo& info)
{
    RequireOwnerThread();
    if (!initialized_ || device_ == nullptr)
        FailContract("TextureManager must be initialized before reserving a texture.");
    if (textureSet == nullptr)
    {
        auto created = std::make_shared<D3D12TextureSet>();
        if (!InitializeDescriptorBlock(*created))
            return std::string(NoFreeBlockReason);
        // The block's descriptors are null views; the slot's stays one until its texture arrives.
        created->Append(info, nullptr);
        RegisterTextureSet(created);
        return TextureSetHandle{created};
    }
    const std::shared_ptr<D3D12TextureSet> target = RequireOwnedTextureSet(textureSet);
    if (index && *index >= target->Size())
        FailContract("The reserved texture slot does not exist.");
    if (!index && target->Size() >= MaxTexturesPerSet)
        FailContract("A texture descriptor table cannot contain more than 64 images.");
    if (index)
        target->Expect(*index, info);
    else
        target->Append(info, nullptr);
    return textureSet;
}

std::optional<std::string> TextureManager::Impl::FillTexture(
    const TextureSetHandle& textureSet,
    const std::size_t index,
    const DecodedImage& image)
{
    RequireOwnerThread();
    if (!initialized_ || device_ == nullptr || commandQueue_ == nullptr)
        FailContract("TextureManager must be initialized before filling a texture.");
    if (textureSet == nullptr)
        FailContract("Filling a texture requires an existing set.");
    const std::shared_ptr<D3D12TextureSet> target = RequireOwnedTextureSet(textureSet);
    if (index >= target->Size())
        FailContract("The filled texture slot does not exist.");
    const PixelView pixels = View(image);
    auto made = TryCreateImageTexture(TextureDescription(pixels.width, pixels.height, pixels.MipCount()));
    if (std::string* const failure = std::get_if<std::string>(&made))
        return std::move(*failure);
    RecordTextureUpload(pixels, std::get<ComPtr<ID3D12Resource>>(std::move(made)), index, target);
    return std::nullopt;
}

std::variant<TextureSetHandle, std::string> TextureManager::Impl::UploadImage(
    const TextureSetHandle& textureSet,
    const std::optional<std::size_t> replacedIndex,
    const PixelView& image)
{
    // A null set starts a new descriptor block; otherwise the slot is the next one or the replaced one.
    std::shared_ptr<D3D12TextureSet> target;
    std::size_t index = 0;
    if (textureSet == nullptr)
    {
        target = std::make_shared<D3D12TextureSet>();
        if (!InitializeDescriptorBlock(*target))
            return std::string(NoFreeBlockReason);
    }
    else
    {
        target = RequireOwnedTextureSet(textureSet);
        index = replacedIndex.value_or(target->Size());
        if (replacedIndex && *replacedIndex >= target->Size())
            FailContract("The replaced texture slot does not exist.");
        if (index >= MaxTexturesPerSet)
            FailContract("A texture descriptor table cannot contain more than 64 images.");
    }

    RecordTextureUpload(image, index, target);
    if (textureSet == nullptr)
        RegisterTextureSet(target);
    return TextureSetHandle{target};
}

std::variant<RenderTargetTextureHandle, std::string> TextureManager::Impl::CreateRenderTargetTexture(
    const std::uint32_t width,
    const std::uint32_t height)
{
    RequireOwnerThread();
    const bool ready = initialized_ && device_ != nullptr;
    if (!ready || width == 0 || height == 0)
    {
        FailContract(
            "A render-target texture requires an initialized manager "
            "and a positive size.");
    }
    auto target = std::make_shared<D3D12RenderTargetTexture>();
    auto textureSet = std::make_shared<D3D12TextureSet>();
    // The descriptor comes first: without one nothing else is made, and the heap is as it was.
    const std::optional<D3D12_CPU_DESCRIPTOR_HANDLE> descriptor = InitializeRenderTargetDescriptor(*textureSet);
    if (!descriptor)
        return std::string(NoRenderTargetDescriptorReason);
    const D3D12_CPU_DESCRIPTOR_HANDLE descriptorBlock = *descriptor;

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
    return RenderTargetTextureHandle{std::move(target)};
}

void TextureManager::Impl::ValidateTextureSetRequest(const std::size_t imageCount) const
{
    if (!initialized_ || device_ == nullptr || commandQueue_ == nullptr)
    {
        FailContract(
            "TextureManager must be initialized before loading images.");
    }
    if (imageCount == 0 || imageCount > MaxTexturesPerSet)
    {
        FailContract(
            "A texture set must contain between 1 and 64 images.");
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

std::optional<D3D12_CPU_DESCRIPTOR_HANDLE> TextureManager::Impl::InitializeDescriptorBlock(
    TextureSet& textureSet)
{
    CollectCompletedUploads();
    D3D12TextureSet& concreteSet = RequireTextureSet(textureSet);
    auto allocation = descriptorBlocks_->Acquire(descriptorBlocks_);
    if (allocation == nullptr)
        return std::nullopt;
    const std::uint32_t offset = allocation->offset;
    AssignDescriptors(concreteSet, std::move(allocation), offset);
    const D3D12_CPU_DESCRIPTOR_HANDLE cpuBlockStart = concreteSet.cpuDescriptorStart;

    // Fill the fixed-size shader array with safe null SRVs first. Valid
    // images overwrite only the descriptors they use.
    for (std::uint32_t index = 0; index < MaxTexturesPerSet; ++index)
        WriteNullShaderView(*device_, OffsetCpuDescriptor(cpuBlockStart, index, descriptorSize_));
    return cpuBlockStart;
}

std::optional<D3D12_CPU_DESCRIPTOR_HANDLE> TextureManager::Impl::InitializeRenderTargetDescriptor(
    TextureSet& textureSet)
{
    CollectCompletedUploads();
    auto single = descriptorBlocks_->AcquireSingle(descriptorBlocks_);
    // With its own region full a target takes a block, and none while the run holds more targets and sets than both
    // regions have room for.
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

void TextureManager::Impl::RecordTextureUpload(const PixelView& image, const std::size_t descriptorIndex,
    const std::shared_ptr<D3D12TextureSet>& textureSet)
{
    RecordTextureUpload(
        image, CreateImageTexture(TextureDescription(image.width, image.height, image.MipCount())), descriptorIndex,
        textureSet);
}

void TextureManager::Impl::RecordTextureUpload(const PixelView& image, ComPtr<ID3D12Resource> texture,
    const std::size_t descriptorIndex, const std::shared_ptr<D3D12TextureSet>& textureSet)
{
    const D3D12_RESOURCE_DESC textureDescription =
        TextureDescription(image.width, image.height, image.MipCount());
    // What can fail comes first (the texture was made before this): the batch must never hold a copy into a texture
    // nothing keeps.
    const FilledUpload upload = FillUpload(image, textureDescription);
    uploads_.Keep(textureSet);
    RecordCopyToTexture(upload, *texture.Get());
    // The descriptor overwrites one null entry in this TextureSet's fixed
    // 64-slot SRV block; differently sized Texture2D resources stay
    // independent.
    WriteShaderView(*texture.Get(), OffsetCpuDescriptor(
        textureSet->cpuDescriptorStart,
        static_cast<std::uint32_t>(descriptorIndex),
        descriptorSize_));

    // A slot below the set's size is a replacement; the slot at its end is an append.
    const bool replaces = descriptorIndex < textureSet->Size();
    D3D12Detail::RecordFrameNote(frameDraws_, replaces
            ? "image texture replaced (slot in its block, width and height)"
            : "image texture added (slot in its block, width and height)",
        descriptorIndex, (static_cast<std::uint64_t>(image.width) << 32) | image.height);
    // The replaced texture leaves with this batch: its fence is signalled on the render queue after every
    // frame submitted so far, so no queued draw can still read it. Counting frames is the caller's first
    // guard (Visual2D retires the slot through the frame ring); this one does not depend on that count.
    const TextureInfo info{image.width, image.height, image.MipCount(), image.reduced, image.stamp};
    if (!replaces)
        textureSet->Append(info, std::move(texture));
    // A reserved slot that never had a texture gives none back.
    else if (ComPtr<ID3D12Resource> replaced = textureSet->Replace(descriptorIndex, info, std::move(texture)))
        uploads_.Keep(std::move(replaced));
    uploads_.SubmitIfLarge();
}

// The default-heap destination, in the copy-destination state.
std::variant<ComPtr<ID3D12Resource>, std::string> TextureManager::Impl::TryCreateImageTexture(
    const D3D12_RESOURCE_DESC& description) const
{
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ComPtr<ID3D12Resource> texture;
    const HRESULT created = device_->CreateCommittedResource(
        &defaultHeap,
        D3D12_HEAP_FLAG_NONE,
        &description,
        D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr,
        IID_PPV_ARGS(texture.ReleaseAndGetAddressOf()));
    // A lost device is reported as one; any other failure is this texture's alone.
    if (D3D12Detail::IsDeviceLoss(created))
        D3D12Detail::ThrowIfFailed(created, "Create GPU texture");
    if (FAILED(created))
        return D3D12Detail::FailureMessage(created, "Create GPU texture");
    D3D12Detail::SetDebugName(*texture.Get(), L"Image texture");
    return texture;
}

ComPtr<ID3D12Resource> TextureManager::Impl::CreateImageTexture(const D3D12_RESOURCE_DESC& description) const
{
    auto made = TryCreateImageTexture(description);
    if (const std::string* const failure = std::get_if<std::string>(&made))
        // style-allow(throw): a real error (2-A); Engine::Run reports it.
        throw std::runtime_error(*failure);
    return std::get<ComPtr<ID3D12Resource>>(std::move(made));
}

// Queries the exact upload footprint each level's row alignment needs, then copies each level's tightly packed RGBA
// rows into it without changing their dimensions.
TextureManager::Impl::FilledUpload TextureManager::Impl::FillUpload(
    const PixelView& image, const D3D12_RESOURCE_DESC& textureDescription)
{
    FilledUpload upload;
    upload.levelCount = image.MipCount();
    std::array<UINT, D3D12_REQ_MIP_LEVELS> rowCounts{};
    UINT64 uploadByteCount = 0;
    device_->GetCopyableFootprints(
        &textureDescription,
        0,
        upload.levelCount,
        0,
        upload.footprints.data(),
        rowCounts.data(),
        nullptr,
        &uploadByteCount);

    const D3D12Detail::TextureUploadQueue::Space space = uploads_.Allocate(uploadByteCount);
    upload.buffer = space.buffer;
    for (UINT level = 0; level < upload.levelCount; ++level)
    {
        // A pixel image is its one level at the front of its pixels.
        const std::uint32_t width = image.levels.empty() ? image.width : image.levels[level].width;
        const std::size_t start = image.levels.empty() ? 0 : image.levels[level].offset;
        const std::size_t sourceStride = static_cast<std::size_t>(width) * 4;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint = upload.footprints[level];
        for (UINT row = 0; row < rowCounts[level]; ++row)
        {
            const std::size_t rowStart =
                static_cast<std::size_t>(footprint.Offset) + static_cast<std::size_t>(row) * footprint.Footprint.RowPitch;
            const std::span<std::byte> line = space.bytes.subspan(rowStart, sourceStride);
            std::memcpy(line.data(), image.pixels.data() + start + static_cast<std::size_t>(row) * sourceStride,
                        line.size());
        }
        // The rows were placed from the start of the image's room; the copy reads from the start of the buffer.
        footprint.Offset += space.offset;
    }
    return upload;
}

// Records a copy per level and one transition of them all, so the texture is shader-readable for every command list
// submitted after the batch.
void TextureManager::Impl::RecordCopyToTexture(const FilledUpload& upload, ID3D12Resource& texture)
{
    ID3D12GraphicsCommandList& commands = uploads_.Commands();
    for (UINT level = 0; level < upload.levelCount; ++level)
    {
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = upload.buffer;
        source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint = upload.footprints[level];
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = &texture;
        destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        destination.SubresourceIndex = level;
        commands.CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    }

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = &texture;
    barrier.Transition.Subresource =
        D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    commands.ResourceBarrier(1, &barrier);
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
    uploads_.CollectCompleted();
}

void TextureManager::Impl::SubmitUploads()
{
    RequireOwnerThread();
    uploads_.Submit();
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
        FailContract(
            "A GPU descriptor table requires an initialized manager and texture set.");
    }
    return RequireOwnedTextureSet(textureSet)->gpuDescriptorStart;
}

TextureDescriptorBlock TextureManager::Impl::AcquireDescriptorBlock()
{
    RequireOwnerThread();
    if (!initialized_)
        FailContract("A descriptor block requires an initialized texture manager.");
    auto lease = descriptorBlocks_->Acquire(descriptorBlocks_);
    // The glyph atlases take their blocks when the renderer starts, before anything else can.
    if (lease == nullptr)
        FailContract("A glyph atlas found no free texture descriptor block at start.");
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
        FailContract(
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
        FailContract(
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

std::variant<TextureSetHandle, std::string> TextureManager::TryLoadTextureSet(
    const std::span<const ImageRequest> requests)
{
    return implementation_->LoadTextureSet(requests);
}

std::variant<TextureSetHandle, std::string> TextureManager::TryLoadTextureSet(
    const std::span<const std::filesystem::path> paths)
{
    const std::vector<ImageRequest> requests = RequestsAtFileSize(paths);
    return implementation_->LoadTextureSet(requests);
}

std::variant<TextureSetHandle, std::string> TextureManager::TryAppendTexture(
    const TextureSetHandle& textureSet, const std::filesystem::path& path, const ImageFit fit)
{
    return implementation_->AppendTexture(textureSet, ImageRequest{path, fit});
}

std::variant<TextureSetHandle, std::string> TextureManager::TryCreateTextureSet(
    const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
{
    return implementation_->UploadPixels({}, std::nullopt, width, height, rgba8);
}

std::variant<TextureSetHandle, std::string> TextureManager::TryAppendTexture(const TextureSetHandle& textureSet,
    const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
{
    if (textureSet == nullptr)
        FailContract("Appending a texture requires an existing set.");
    return implementation_->UploadPixels(textureSet, std::nullopt, width, height, rgba8);
}

void TextureManager::ReplaceTexture(const TextureSetHandle& textureSet, const std::size_t index,
    const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
{
    if (textureSet == nullptr)
        FailContract("Replacing a texture requires an existing set.");
    // A slot of an existing set takes no block, so the upload cannot return a reason.
    static_cast<void>(implementation_->UploadPixels(textureSet, index, width, height, rgba8));
}

std::optional<std::string> TextureManager::TryReplaceTexture(const TextureSetHandle& textureSet,
    const std::size_t index, const std::filesystem::path& path, const ImageFit fit)
{
    return implementation_->ReplaceTexture(textureSet, index, ImageRequest{path, fit});
}

std::variant<RenderTargetTextureHandle, std::string> TextureManager::CreateRenderTargetTexture(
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

void TextureRenderingBackend::SubmitUploads(TextureManager& textures)
{
    textures.implementation_->SubmitUploads();
}

std::variant<TextureSetHandle, std::string> TextureRenderingBackend::ReserveTexture(TextureManager& textures,
    const TextureSetHandle& textureSet, const std::optional<std::size_t> index, const TextureInfo& info)
{
    return textures.implementation_->ReserveTexture(textureSet, index, info);
}

std::optional<std::string> TextureRenderingBackend::FillTexture(TextureManager& textures,
    const TextureSetHandle& textureSet, const std::size_t index, const D3D12Detail::DecodedImage& image)
{
    return textures.implementation_->FillTexture(textureSet, index, image);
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

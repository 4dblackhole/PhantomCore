#include "Texture/TextureUploadQueue.h"
#include "Contract/ContractFailure.h"
#include "Renderer/CommandAllocator.h"
#include "Renderer/D3D12Error.h"
#include "Renderer/D3D12ResourceDescriptions.h"
#include "Renderer/FenceWait.h"

#include <Windows.h>

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace PhantomCore
{
using Microsoft::WRL::ComPtr;

namespace D3D12Detail
{
namespace
{
    // One page holds a screen's worth of small images. A larger image gets a buffer of its own size, which is not
    // kept afterwards.
    constexpr std::uint64_t PageBytes = 4ULL * 1024 * 1024;
    // What stays for the next batches once the GPU is done: enough for one batch per frame in flight and the open one.
    constexpr std::size_t IdleRecorderLimit = 3;
    constexpr std::size_t IdlePageLimit = 2;
    // A batch no frame submits is submitted at either size: its buffers do not pile up, and it does not hold many of
    // the descriptor heap's blocks (64) for sets that were released again.
    constexpr std::uint64_t LargeBatchBytes = 64ULL * 1024 * 1024;
    constexpr std::size_t LargeBatchSets = 8;

    [[nodiscard]] constexpr std::uint64_t AlignForCopy(const std::uint64_t offset) noexcept
    {
        constexpr std::uint64_t Alignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
        return (offset + Alignment - 1) / Alignment * Alignment;
    }
}

void TextureUploadQueue::Initialize(
    ID3D12Device& device, ID3D12CommandQueue& queue, FrameDrawRecorder* const frameDraws)
{
    if (device_ != nullptr)
        FailContract("The texture upload queue is already initialized.");
    ThrowIfFailed(device.CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence_.ReleaseAndGetAddressOf())),
        "Create texture upload fence");
    SetDebugName(*fence_.Get(), L"Texture upload fence");
    fenceEvent_.Reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!fenceEvent_)
        // style-allow(throw): a real error (2-A): Windows has no event left at start; Engine::Run reports it.
        throw std::runtime_error("CreateEventW failed for texture uploads.");
    device_ = &device;
    queue_ = &queue;
    frameDraws_ = frameDraws;
}

void TextureUploadQueue::Shutdown() noexcept
{
    open_.reset();
    if (!submitted_.empty())
    {
        Batch& last = submitted_.back();
        if (!last.fence)
        {
            // A failed submission signal must not leave a fence value that is never reached. Retry once while the
            // resources live.
            const std::uint64_t value = nextFenceValue_++;
            if (SUCCEEDED(queue_->Signal(fence_.Get(), value)))
                last.fence = value;
        }
        // A lost or hung-and-removed device ends the wait as well; its uploads are released either way.
        if (last.fence)
            static_cast<void>(WaitForFenceValue(*device_, *fence_.Get(), fenceEvent_.Get(), *last.fence));
    }
    submitted_.clear();
    idleRecorders_.clear();
    idlePages_.clear();
    fenceEvent_.Reset();
    fence_.Reset();
    nextFenceValue_ = 1;
    device_ = nullptr;
    queue_ = nullptr;
    frameDraws_ = nullptr;
}

TextureUploadQueue::Batch& TextureUploadQueue::OpenBatch()
{
    if (open_)
        return *open_;
    if (device_ == nullptr)
        FailContract("A texture upload requires an initialized upload queue.");
    CollectCompleted();
    Recorder recorder = TakeRecorder();
    open_.emplace().recorder = std::move(recorder);
    return *open_;
}

TextureUploadQueue::Recorder TextureUploadQueue::TakeRecorder()
{
    if (!idleRecorders_.empty())
    {
        Recorder recorder = std::move(idleRecorders_.back());
        idleRecorders_.pop_back();
        ThrowIfFailed(recorder.allocator->Reset(), "Reset texture upload allocator");
        ThrowIfFailed(recorder.commands->Reset(recorder.allocator.Get(), nullptr), "Reset texture upload list");
        return recorder;
    }
    Recorder recorder;
    recorder.allocator = CreateCommandAllocator(*device_, "Create texture upload allocator");
    SetDebugName(*recorder.allocator.Get(), L"Texture upload allocator");
    ThrowIfFailed(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, recorder.allocator.Get(), nullptr,
                      IID_PPV_ARGS(recorder.commands.GetAddressOf())),
        "Create texture upload list");
    // Named for the device-removed data, which lists command lists by name.
    SetDebugName(*recorder.commands.Get(), L"Texture upload");
    return recorder;
}

TextureUploadQueue::Page TextureUploadQueue::TakePage(const std::uint64_t byteCount)
{
    if (byteCount <= PageBytes && !idlePages_.empty())
    {
        Page page = std::move(idlePages_.back());
        idlePages_.pop_back();
        return page;
    }
    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    const D3D12_RESOURCE_DESC description = BufferDescription(std::max(byteCount, PageBytes));
    ComPtr<ID3D12Resource> buffer;
    ThrowIfFailed(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &description,
                      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(buffer.GetAddressOf())),
        "Create texture upload buffer");
    SetDebugName(*buffer.Get(), L"Image upload buffer");
    const D3D12_RANGE noReads{0, 0};
    return {MappedBuffer(std::move(buffer), &noReads, "Map texture upload buffer"), 0};
}

TextureUploadQueue::Space TextureUploadQueue::Allocate(const std::uint64_t byteCount)
{
    Batch& batch = OpenBatch();
    const auto roomIn = [byteCount](const Page& page)
    {
        const std::uint64_t start = AlignForCopy(page.used);
        const std::uint64_t capacity = page.buffer.Data().size();
        return start <= capacity && byteCount <= capacity - start;
    };
    auto page = std::ranges::find_if(batch.pages, roomIn);
    if (page == batch.pages.end())
    {
        batch.pages.push_back(TakePage(byteCount));
        page = std::prev(batch.pages.end());
    }
    const std::uint64_t start = AlignForCopy(page->used);
    page->used = start + byteCount;
    batch.byteCount += byteCount;
    return {page->buffer.Resource(), start,
        page->buffer.Data().subspan(static_cast<std::size_t>(start), static_cast<std::size_t>(byteCount))};
}

ID3D12GraphicsCommandList& TextureUploadQueue::Commands()
{
    return *OpenBatch().recorder.commands.Get();
}

void TextureUploadQueue::Keep(std::shared_ptr<const void> destination)
{
    // The images of one set come one after another, so looking at the last one is enough to hold a set once.
    auto& destinations = OpenBatch().destinations;
    if (destinations.empty() || destinations.back() != destination)
        destinations.push_back(std::move(destination));
}

void TextureUploadQueue::Keep(ComPtr<ID3D12Resource> replacedTexture)
{
    OpenBatch().replacedTextures.push_back(std::move(replacedTexture));
}

void TextureUploadQueue::Submit()
{
    if (!open_)
        return;
    // The batch is in submitted_ before the queue takes it, so nothing the GPU may read is ever without an owner.
    submitted_.push_back(std::move(*open_));
    open_.reset();
    Batch& batch = submitted_.back();
    if (const HRESULT closed = batch.recorder.commands->Close(); FAILED(closed))
    {
        submitted_.pop_back(); // Never submitted, so the GPU reads none of it.
        ThrowIfFailed(closed, "Close texture upload list");
    }
    ID3D12CommandList* const commands[]{batch.recorder.commands.Get()};
    queue_->ExecuteCommandLists(1, commands);
    RecordFrameNote(frameDraws_, "texture uploads submitted (sets written, bytes)", batch.destinations.size(),
        batch.byteCount);
    const std::uint64_t value = nextFenceValue_++;
    ThrowIfFailed(queue_->Signal(fence_.Get(), value), "Signal texture upload fence");
    batch.fence = value;
}

void TextureUploadQueue::SubmitIfLarge()
{
    if (open_ && (open_->byteCount >= LargeBatchBytes || open_->destinations.size() >= LargeBatchSets))
        Submit();
}

void TextureUploadQueue::CollectCompleted()
{
    if (submitted_.empty())
        return;
    const std::uint64_t completed = fence_->GetCompletedValue();
    std::uint64_t released = 0;
    while (!submitted_.empty() && submitted_.front().fence && completed >= *submitted_.front().fence)
    {
        Recycle(submitted_.front());
        submitted_.pop_front();
        ++released;
    }
    if (released != 0)
        RecordFrameNote(frameDraws_, "finished texture uploads released (count, 0)", released);
}

void TextureUploadQueue::Recycle(Batch& batch)
{
    if (idleRecorders_.size() < IdleRecorderLimit)
        idleRecorders_.push_back(std::move(batch.recorder));
    for (Page& page : batch.pages)
    {
        if (idlePages_.size() >= IdlePageLimit)
            break;
        if (page.buffer.Data().size() != PageBytes)
            continue;
        page.used = 0;
        idlePages_.push_back(std::move(page));
    }
}
}

} // namespace PhantomCore

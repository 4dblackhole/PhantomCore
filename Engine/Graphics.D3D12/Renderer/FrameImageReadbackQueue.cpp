#include "Renderer/FrameImageReadbackQueue.h"
#include "Renderer/D3D12ResourceDescriptions.h"
#include "Renderer/MappedBuffer.h"
#include "Contract/ContractFailure.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>

namespace PhantomCore
{
using Microsoft::WRL::ComPtr;

namespace
{
    // A cancelled or unreadable frame is an outcome of the request, not an error of the renderer.
    [[nodiscard]] std::exception_ptr Cancelled()
    {
        return std::make_exception_ptr(std::runtime_error(
            "Frame image readback was cancelled: the frame was not submitted or the device was lost."));
    }
    [[nodiscard]] std::exception_ptr Unreadable()
    {
        return std::make_exception_ptr(std::runtime_error("Failed to map a completed frame image for CPU access."));
    }

    // The buffer of a completed frame image, mapped for the CPU while the image lives.
    class MappedReadback final : public FrameImage::Memory
    {
    public:
        explicit MappedReadback(PooledReadback buffer) noexcept : buffer_(std::move(buffer)) {}
        ~MappedReadback() override
        {
            if (!mapped_)
                return;
            const D3D12_RANGE noWrites{0, 0};
            buffer_.Get()->Unmap(D3D12Detail::BufferSubresource, &noWrites);
        }

        // The first bufferSize bytes of the buffer for the CPU to read; empty when it cannot be mapped.
        [[nodiscard]] std::span<const std::uint8_t> Map(const std::uint64_t bufferSize) noexcept
        {
            const D3D12_RANGE range{0, static_cast<SIZE_T>(bufferSize)};
            void* data = nullptr;
            mapped_ = SUCCEEDED(buffer_.Get()->Map(D3D12Detail::BufferSubresource, &range, &data));
            if (!mapped_)
                return {};
            return {static_cast<const std::uint8_t*>(data), static_cast<std::size_t>(bufferSize)};
        }

    private:
        // Goes back to the pool after the destructor unmapped it.
        PooledReadback buffer_;
        bool mapped_{};
    };
}

FrameImageReadbackQueue::FrameImageReadbackQueue(ID3D12Device& device, std::uint32_t frameCount)
    : device_(device), frames_(frameCount)
{
}

FrameImageReadbackQueue::~FrameImageReadbackQueue()
{
    for (auto& frame : frames_)
        for (auto& file : frame.files)
            writer_.Abandon(*file.save, {ImageFileOutcome::Cancelled, 0, {}}, nullptr);
}

void FrameImageReadbackQueue::BeginFrame(
    std::uint32_t frameIndex, std::uint64_t renderIndex, ID3D12Resource& target)
{
    frameIndex_ = frameIndex;
    renderIndex_ = renderIndex;
    target_ = &target;
    recording_ = true;
}

void FrameImageReadbackQueue::RequireRecording(const std::uint64_t renderIndex) const
{
    if (!recording_ || renderIndex != renderIndex_)
        FailContract("A frame image request requires the current frame's RenderContext.");
}

std::shared_future<RgbaImage> FrameImageReadbackQueue::Request(std::uint64_t renderIndex)
{
    RequireRecording(renderIndex);
    auto& pending = frames_.at(frameIndex_).image;
    if (!pending)
        pending.emplace(CreatePendingImage());
    return pending->future;
}

std::shared_future<FrameImage> FrameImageReadbackQueue::RequestFrameImage(const std::uint64_t renderIndex)
{
    RequireRecording(renderIndex);
    auto& pending = frames_.at(frameIndex_).frameImage;
    if (!pending)
        pending.emplace(CreatePendingFrameImage());
    return pending->future;
}

std::shared_ptr<const ImageFileSave> FrameImageReadbackQueue::RequestFile(
    const std::uint64_t renderIndex, std::filesystem::path path)
{
    RequireRecording(renderIndex);
    Readback readback = Layout();
    auto save = std::make_shared<ImageFileSave>();
    if (!writer_.TryReserve())
    {
        save->Finish({ImageFileOutcome::Busy, 0, {}});
        return save;
    }
    readback.buffer = writer_.TakeIdleBuffer(readback.bufferSize);
    if (readback.buffer == nullptr)
    {
        if (const HRESULT created = CreateBuffer(readback); FAILED(created))
        {
            writer_.Abandon(*save, {ImageFileOutcome::Failed, static_cast<std::int32_t>(created),
                                    "Allocate a frame image readback buffer"}, nullptr);
            return save;
        }
    }
    frames_.at(frameIndex_).files.push_back({std::move(readback), std::move(path), save});
    return save;
}

FrameImageReadbackQueue::Readback FrameImageReadbackQueue::Layout() const
{
    const auto targetDescription = target_->GetDesc();
    if (targetDescription.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
        FailContract("Frame image readback requires an RGBA output target.");
    Readback readback;
    readback.width = static_cast<std::uint32_t>(targetDescription.Width);
    readback.height = targetDescription.Height;
    device_.GetCopyableFootprints(&targetDescription, 0, 1, 0, &readback.footprint, nullptr, nullptr,
                                 &readback.bufferSize);
    return readback;
}

HRESULT FrameImageReadbackQueue::CreateBuffer(Readback& readback) const
{
    const D3D12_RESOURCE_DESC buffer = D3D12Detail::BufferDescription(readback.bufferSize);
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = D3D12_HEAP_TYPE_READBACK;
    const HRESULT created = device_.CreateCommittedResource(
        &properties, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
        IID_PPV_ARGS(readback.buffer.ReleaseAndGetAddressOf()));
    if (SUCCEEDED(created))
        D3D12Detail::SetDebugName(*readback.buffer.Get(), L"Frame image readback");
    return created;
}

FrameImageReadbackQueue::PendingImage FrameImageReadbackQueue::CreatePendingImage() const
{
    PendingImage pending;
    pending.readback = Layout();
    pending.image.width = pending.readback.width;
    pending.image.height = pending.readback.height;
    pending.image.pixels.resize(static_cast<std::size_t>(pending.image.width) * pending.image.height * 4);
    RequireBuffer(pending.readback);
    pending.future = pending.promise.get_future().share();
    return pending;
}

void FrameImageReadbackQueue::RequireBuffer(Readback& readback) const
{
    if (FAILED(CreateBuffer(readback)))
        // style-allow(throw): a real error (2-A): the GPU has no memory for the buffer; Engine::Run reports it.
        throw std::runtime_error("Failed to allocate a frame image readback buffer.");
}

FrameImageReadbackQueue::PendingFrameImage FrameImageReadbackQueue::CreatePendingFrameImage() const
{
    PendingFrameImage pending;
    pending.readback = Layout();
    pending.buffer = frameImages_->Take(pending.readback.bufferSize);
    if (!pending.buffer)
    {
        RequireBuffer(pending.readback);
        pending.buffer = frameImages_->Adopt(std::move(pending.readback.buffer));
    }
    pending.future = pending.promise.get_future().share();
    return pending;
}

void FrameImageReadbackQueue::RecordCopy(ID3D12GraphicsCommandList& commands)
{
    recording_ = false;
    // The back buffer is not needed after this copy, and Resize may release it before the next BeginFrame.
    ID3D12Resource* const target = std::exchange(target_, nullptr);
    auto& frame = frames_.at(frameIndex_);
    const bool wanted = frame.image || frame.frameImage || !frame.files.empty();
    if (!wanted)
        return;

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {target, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                          D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
    commands.ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = target;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const auto copy = [&](const Readback& readback, ID3D12Resource* const buffer)
    {
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = buffer;
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        destination.PlacedFootprint = readback.footprint;
        commands.CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    };
    if (frame.image)
        copy(frame.image->readback, frame.image->readback.buffer.Get());
    if (frame.frameImage)
        copy(frame.frameImage->readback, frame.frameImage->buffer.Get());
    for (const auto& file : frame.files)
        copy(file.readback, file.readback.buffer.Get());
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    commands.ResourceBarrier(1, &barrier);
}

void FrameImageReadbackQueue::MarkSubmitted() noexcept
{
    frames_[frameIndex_].submitted = true;
}

bool FrameImageReadbackQueue::CopyPixels(PendingImage& pending)
{
    const Readback& readback = pending.readback;
    const D3D12_RANGE range{0, static_cast<SIZE_T>(readback.bufferSize)};
    const D3D12Detail::ScopedMap mapped(*readback.buffer.Get(), &range, false);
    if (FAILED(mapped.Result()))
        return false;
    const std::span<const std::byte> bytes = mapped.Data().subspan(readback.footprint.Offset);
    const std::size_t rowBytes = static_cast<std::size_t>(pending.image.width) * 4;
    for (std::uint32_t row = 0; row < pending.image.height; ++row)
    {
        const std::span<const std::byte> line =
            bytes.subspan(static_cast<std::size_t>(row) * readback.footprint.Footprint.RowPitch, rowBytes);
        std::memcpy(pending.image.pixels.data() + row * rowBytes, line.data(), line.size());
    }
    return true;
}

void FrameImageReadbackQueue::Complete(PendingFrameImage& pending)
{
    const Readback& readback = pending.readback;
    auto memory = std::make_unique<MappedReadback>(std::move(pending.buffer));
    const std::span<const std::uint8_t> bytes = memory->Map(readback.bufferSize);
    if (bytes.empty())
    {
        pending.promise.set_exception(Unreadable());
        return;
    }
    // The last row ends with its pixels: the buffer has no padding after them.
    const std::uint32_t rowBytes = readback.footprint.Footprint.RowPitch;
    const std::size_t used = static_cast<std::size_t>(rowBytes) * (readback.height - 1) +
        static_cast<std::size_t>(readback.width) * 4;
    pending.promise.set_value(FrameImage(readback.width, readback.height, rowBytes,
        bytes.subspan(static_cast<std::size_t>(readback.footprint.Offset), used), std::move(memory)));
}

void FrameImageReadbackQueue::CompleteFrame(std::uint32_t frameIndex)
{
    FrameRequests frame = std::exchange(frames_.at(frameIndex), FrameRequests{});
    // A lost device ends every fence wait as if the GPU had finished, so its copies may never have run: the frame
    // counts as not drawn. A cancelled or unreadable frame is an outcome of the request, not an error of the renderer.
    const bool drawn = frame.submitted && SUCCEEDED(device_.GetDeviceRemovedReason());
    for (auto& file : frame.files)
    {
        if (!drawn)
        {
            writer_.Abandon(*file.save, {ImageFileOutcome::Cancelled, 0, {}}, std::move(file.readback.buffer));
            continue;
        }
        const Readback& readback = file.readback;
        writer_.Enqueue({std::move(file.readback.buffer), readback.footprint, readback.width, readback.height,
                         std::move(file.path), std::move(file.save)});
    }
    if (frame.frameImage && drawn)
        Complete(*frame.frameImage);
    else if (frame.frameImage)
        frame.frameImage->promise.set_exception(Cancelled());
    if (!frame.image)
        return;
    PendingImage& pending = *frame.image;
    if (!drawn)
    {
        pending.promise.set_exception(Cancelled());
        return;
    }
    if (!CopyPixels(pending))
    {
        pending.promise.set_exception(Unreadable());
        return;
    }
    pending.promise.set_value(std::move(pending.image));
}

void FrameImageReadbackQueue::CompleteAll()
{
    recording_ = false;
    target_ = nullptr;
    for (std::uint32_t index = 0; index < frames_.size(); ++index)
        CompleteFrame(index);
}

} // namespace PhantomCore

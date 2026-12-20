#include "Renderer/FrameImageFileWriter.h"

#include "Renderer/MappedBuffer.h"
#include "System/BackgroundWork.h"
#include "Texture/ImageFileEncoding.h"

#include <Windows.h>
#include <objbase.h>

#include <exception>
#include <utility>

namespace PhantomCore
{
using Microsoft::WRL::ComPtr;

namespace
{
    // Reads the job's readback memory in place: the encoder converts it a few rows at a time.
    [[nodiscard]] ImageFileResult Write(const FrameImageFileJob& job)
    {
        // The whole buffer: its last row is not padded to RowPitch, so the size is the buffer's own.
        const D3D12_RANGE range{0, static_cast<SIZE_T>(job.buffer->GetDesc().Width)};
        const D3D12Detail::ScopedMap mapped(*job.buffer.Get(), &range, false);
        if (FAILED(mapped.Result()))
            return {ImageFileOutcome::Failed, static_cast<std::int32_t>(mapped.Result()), "Map the frame image"};
        const D3D12Detail::RgbaRows rows{mapped.Data().subspan(job.footprint.Offset), job.width, job.height,
                                         job.footprint.Footprint.RowPitch};
        return D3D12Detail::WritePngFile(rows, job.path);
    }
} // namespace

bool FrameImageFileWriter::TryReserve() noexcept
{
    const std::scoped_lock lock(mutex_);
    if (pending_ >= MaxPendingFrameImageFiles)
        return false;
    ++pending_;
    return true;
}

void FrameImageFileWriter::Abandon(ImageFileSave& save, ImageFileResult result, ComPtr<ID3D12Resource> buffer) noexcept
{
    Finish(save, std::move(result), std::move(buffer));
}

ComPtr<ID3D12Resource> FrameImageFileWriter::TakeIdleBuffer(const std::uint64_t bufferSize) noexcept
{
    const std::scoped_lock lock(mutex_);
    if (idle_ == nullptr || idle_->GetDesc().Width != bufferSize)
        return nullptr;
    return std::exchange(idle_, nullptr);
}

void FrameImageFileWriter::Enqueue(FrameImageFileJob job) noexcept
{
    // A save that cannot be queued (no thread, no memory) still ends: it fails instead of staying counted forever.
    try
    {
        if (!thread_.joinable())
            thread_ = std::jthread([this](const std::stop_token stop) { Run(stop); });
        const std::scoped_lock lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    catch (const std::exception&) // style-allow(catch): the failed queueing is the save's outcome, not the frame's.
    {
        Finish(*job.save, {ImageFileOutcome::Failed, static_cast<std::int32_t>(E_OUTOFMEMORY), "Queue the frame image"},
               std::move(job.buffer));
        return;
    }
    wake_.notify_one();
}

void FrameImageFileWriter::Finish(ImageFileSave& save, ImageFileResult result, ComPtr<ID3D12Resource> buffer) noexcept
{
    {
        const std::scoped_lock lock(mutex_);
        // The newest buffer has the current frame size; an older idle one is released.
        if (buffer != nullptr)
            idle_ = std::move(buffer);
        --pending_;
    }
    // Counted down first, so a caller that sees the save finished can request the next file at once.
    save.Finish(std::move(result));
}

void FrameImageFileWriter::Run(const std::stop_token stop)
{
    // WIC needs COM on this thread.
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const struct Apartment final
    {
        bool entered{};
        ~Apartment()
        {
            if (entered)
                CoUninitialize();
        }
    } guard{SUCCEEDED(apartment)};
    for (std::optional<FrameImageFileJob> job = TakeJob(stop); job; job = TakeJob(stop))
        WriteJob(*job, apartment);
}

std::optional<FrameImageFileJob> FrameImageFileWriter::TakeJob(const std::stop_token& stop)
{
    std::optional<FrameImageFileJob> job;
    std::unique_lock lock(mutex_);
    // A stop request ends the waiting, but queued files are still taken: none is dropped at shutdown.
    wake_.wait(lock, stop, [this] { return !jobs_.empty(); });
    if (!jobs_.empty())
    {
        job.emplace(std::move(jobs_.front()));
        jobs_.pop_front();
    }
    return job;
}

void FrameImageFileWriter::WriteJob(FrameImageFileJob& job, const HRESULT apartment) noexcept
{
    BackgroundWork work("save frame image");
    ImageFileResult result{ImageFileOutcome::Failed, static_cast<std::int32_t>(apartment), "Enter COM"};
    try
    {
        if (SUCCEEDED(apartment))
            result = Write(job);
    }
    catch (const std::exception&) // style-allow(catch): an exception must not end the writer thread (std::terminate); the file fails instead.
    {
        result = {ImageFileOutcome::Failed, static_cast<std::int32_t>(E_OUTOFMEMORY), "Write the PNG file"};
    }
    if (result.outcome != ImageFileOutcome::Saved)
        work.Failed();
    Finish(*job.save, std::move(result), std::move(job.buffer));
}

} // namespace PhantomCore

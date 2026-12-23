#include "Texture/ImageReadQueue.h"

#include "Renderer/D3D12Error.h"
#include "System/BackgroundWork.h"

#include <Windows.h>
#include <objbase.h>

#include <algorithm>
#include <exception>
#include <utility>
#include <variant>

namespace PhantomCore::D3D12Detail
{
namespace
{
    [[nodiscard]] std::uint64_t PixelBytes(const DecodeResult& image) noexcept
    {
        const DecodedImage* const decoded = std::get_if<DecodedImage>(&image);
        return decoded == nullptr ? 0 : decoded->pixels.size();
    }

    // One file's pixels, or why it has none. An exception (no WIC, no memory for the pixels) is that file's failure,
    // never the end of the thread.
    [[nodiscard]] DecodeResult DecodeFile(const std::filesystem::path& file, const std::uint32_t step) noexcept
    {
        try
        {
            return DecodeImageFile(file, step);
        }
        catch (const std::exception& error) // style-allow(catch): an exception must not end the worker thread (std::terminate); the file fails instead.
        {
            return std::string(error.what());
        }
    }

    // The pixels of the read's file, or of its fallback when the file gives none (it does not decode, or there was no
    // memory for it); the file's own reason when neither does.
    [[nodiscard]] DecodeResult Decode(const ImageRead& read, const HRESULT apartment) noexcept
    {
        BackgroundWork work("read image");
        if (FAILED(apartment))
        {
            work.Failed();
            return FailureMessage(apartment, "Enter COM to read an image");
        }
        DecodeResult image = DecodeFile(read.path, read.step);
        if (std::holds_alternative<std::string>(image) && !read.fallback.empty())
        {
            DecodeResult replaced = DecodeFile(read.fallback, read.step);
            if (DecodedImage* const pixels = std::get_if<DecodedImage>(&replaced))
            {
                // Another file's pixels under this path: its stamp would tell nothing about the path's own file.
                pixels->stamp.reset();
                image = std::move(replaced);
            }
        }
        if (std::holds_alternative<std::string>(image))
            work.Failed();
        return image;
    }
} // namespace

std::uint64_t ImageReadQueue::Start(ImageRead read)
{
    // The worker comes first: a read is never left queued for a thread that could not be made.
    if (!thread_.joinable())
        thread_ = std::jthread([this](const std::stop_token stop) { Run(stop); });
    std::uint64_t id = 0;
    {
        const std::scoped_lock lock(mutex_);
        id = nextId_++;
        waiting_.push_back({id, std::move(read)});
    }
    work_.notify_one();
    return id;
}

void ImageReadQueue::Cancel(const std::uint64_t id) noexcept
{
    // Finished pixels leave after the lock is released.
    std::optional<FinishedImageRead> dropped;
    {
        const std::scoped_lock lock(mutex_);
        if (decoding_ == id)
        {
            decodingCancelled_ = true;
            return;
        }
        const auto queued = std::ranges::find(waiting_, id, &Job::id);
        if (queued != waiting_.end())
        {
            waiting_.erase(queued);
            return;
        }
        const auto done = std::ranges::find(done_, id, &FinishedImageRead::id);
        if (done == done_.end())
            return;
        doneBytes_ -= PixelBytes(done->image);
        dropped.emplace(std::move(*done));
        done_.erase(done);
    }
    work_.notify_one();
}

std::optional<FinishedImageRead> ImageReadQueue::TakeFinished() noexcept
{
    std::optional<FinishedImageRead> taken;
    {
        const std::scoped_lock lock(mutex_);
        if (done_.empty())
            return std::nullopt;
        taken.emplace(std::move(done_.front()));
        done_.pop_front();
        doneBytes_ -= PixelBytes(taken->image);
    }
    work_.notify_one();
    return taken;
}

void ImageReadQueue::WaitForFinished()
{
    std::unique_lock lock(mutex_);
    // The worker pauses only while finished pixels wait, so one of the two always becomes true.
    finished_.wait(lock, [this] { return !done_.empty() || (waiting_.empty() && !decoding_); });
}

std::size_t ImageReadQueue::Outstanding() noexcept
{
    const std::scoped_lock lock(mutex_);
    const bool decoding = decoding_ && !decodingCancelled_;
    return waiting_.size() + done_.size() + (decoding ? 1 : 0);
}

std::uint64_t ImageReadQueue::WaitingPixelBytes() noexcept
{
    const std::scoped_lock lock(mutex_);
    return doneBytes_;
}

void ImageReadQueue::Run(const std::stop_token& stop)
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
    for (std::optional<Job> job = TakeJob(stop); job; job = TakeJob(stop))
        Finish(job->id, Decode(job->read, apartment));
}

std::optional<ImageReadQueue::Job> ImageReadQueue::TakeJob(const std::stop_token& stop)
{
    std::unique_lock lock(mutex_);
    work_.wait(lock, stop, [this] { return !waiting_.empty() && doneBytes_ < WaitingPixelLimit; });
    // A stopped queue reads nothing more: nobody is left to take the pixels.
    if (stop.stop_requested())
        return std::nullopt;
    std::optional<Job> job{std::move(waiting_.front())};
    waiting_.pop_front();
    decoding_ = job->id;
    decodingCancelled_ = false;
    return job;
}

void ImageReadQueue::Finish(const std::uint64_t id, DecodeResult image) noexcept
{
    {
        const std::scoped_lock lock(mutex_);
        decoding_.reset();
        // A cancelled read's pixels are not kept; they leave with this call, outside the lock.
        if (!std::exchange(decodingCancelled_, false))
        {
            doneBytes_ += PixelBytes(image);
            done_.push_back({id, std::move(image)});
        }
    }
    finished_.notify_all();
}

} // namespace PhantomCore::D3D12Detail

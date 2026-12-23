#pragma once

#include "Texture/ImageFileDecoding.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

// Reads image files on one worker thread, so decoding stays off the render loop. The renderer's owner thread asks
// for a read and takes its pixels when they are there; the worker holds only paths and pixels.
namespace PhantomCore::D3D12Detail
{
// One file image to read.
struct ImageRead final
{
    std::filesystem::path path;
    std::uint32_t step{}; // The size step it is decoded at (ImageFitStep).
    // Read in its place when path does not decode (a skin's image and the built-in one of its name); empty for none.
    std::filesystem::path fallback;
};

// A finished read: the pixels of its path or of its fallback, or why its path did not decode.
struct FinishedImageRead final
{
    std::uint64_t id{};
    DecodeResult image;
};

class ImageReadQueue final
{
public:
    // Finished pixels that wait to be taken before the worker starts another read, so pixels decoded faster than
    // they are uploaded do not pile up without bound. A read already started finishes, so one image larger than
    // this is still read.
    static constexpr std::uint64_t WaitingPixelLimit = 128ULL * 1024 * 1024;

    ImageReadQueue() = default;
    // Drops the reads still waiting and joins after the one being decoded.
    ~ImageReadQueue() = default;
    ImageReadQueue(const ImageReadQueue&) = delete;
    ImageReadQueue& operator=(const ImageReadQueue&) = delete;

    // Queues a read behind the earlier ones and returns its id, which is never 0 and never used again. The thread
    // starts with the first read. Throws only when the thread or the queue's memory cannot be had.
    [[nodiscard]] std::uint64_t Start(ImageRead read);
    // Forgets a read, finished or not: one still waiting is not decoded, and the pixels of one being decoded are
    // dropped when they arrive. An id that is not known does nothing.
    void Cancel(std::uint64_t id) noexcept;
    // The oldest finished read; empty while none has finished.
    [[nodiscard]] std::optional<FinishedImageRead> TakeFinished() noexcept;
    // Returns once a read has finished, or at once when none is waiting or being decoded.
    void WaitForFinished();
    // Reads asked for and not yet taken or cancelled. It takes the queue's lock, like the next one.
    [[nodiscard]] std::size_t Outstanding() noexcept;
    // The pixels of the finished reads that wait to be taken (WaitingPixelLimit).
    [[nodiscard]] std::uint64_t WaitingPixelBytes() noexcept;

private:
    struct Job final
    {
        std::uint64_t id{};
        ImageRead read;
    };

    void Run(const std::stop_token& stop);
    // The next read once the finished ones leave room for its pixels; empty when the queue is stopped.
    [[nodiscard]] std::optional<Job> TakeJob(const std::stop_token& stop);
    void Finish(std::uint64_t id, DecodeResult image) noexcept;

    // Guards everything below except thread_.
    std::mutex mutex_;
    // Wakes the worker: a read was queued or finished pixels were taken.
    std::condition_variable_any work_;
    // Wakes WaitForFinished.
    std::condition_variable finished_;
    std::deque<Job> waiting_;
    std::deque<FinishedImageRead> done_;
    // The pixels done_ holds; the worker starts no other read while they reach WaitingPixelLimit.
    std::uint64_t doneBytes_{};
    // The read being decoded; its pixels are dropped when it was cancelled meanwhile.
    std::optional<std::uint64_t> decoding_;
    bool decodingCancelled_{};
    std::uint64_t nextId_{1};
    // Declared last: it is stopped and joined before the members it uses are destroyed.
    std::jthread thread_;
};

} // namespace PhantomCore::D3D12Detail

#include "Video/VideoFile.h"

#include "Contract/ContractFailure.h"
#include "System/BackgroundWork.h"
#include "System/MediaRuntime.h"
#include "System/PendingFile.h"
#include "Video/Mp4Encoder.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace PhantomCore
{
namespace
{
    // One frame: `picture`, with `share` of `over` mixed in when there is one.
    struct FrameJob
    {
        VideoPicture picture;
        VideoPicture over;
        float share{};
    };
    struct SoundJob
    {
        std::vector<float> samples;
    };
    struct EndJob
    {
    };
    using VideoJob = std::variant<FrameJob, SoundJob, EndJob>;

    [[nodiscard]] VideoFileResult Failure(const HRESULT result, const std::string_view step) noexcept
    {
        return {VideoFileOutcome::Failed, static_cast<std::int32_t>(result), step};
    }

    // `mixed` gets tightly packed rows. The two pictures have one size.
    void Mix(const FrameImage& from, const FrameImage& to, const float share, std::vector<std::uint8_t>& mixed)
    {
        constexpr int Whole = 256;
        const int upper = static_cast<int>(std::clamp(share, 0.0F, 1.0F) * Whole + 0.5F), lower = Whole - upper;
        const std::size_t rowBytes = from.Row(0).size();
        mixed.resize(rowBytes * from.Height());
        for (std::uint32_t row = 0; row < from.Height(); ++row)
            std::ranges::transform(from.Row(row), to.Row(row), mixed.begin() + static_cast<std::ptrdiff_t>(row * rowBytes),
                [=](const int below, const int above) {
                    return static_cast<std::uint8_t>((below * lower + above * upper + Whole / 2) / Whole);
                });
    }
}

// The queue and the thread that empties it into the encoder.
class VideoFileWriter::Worker final
{
public:
    explicit Worker(VideoFileSettings settings) : settings_(std::move(settings))
    {
        thread_ = std::jthread([this](const std::stop_token stop) { Run(stop); });
    }

    void Add(VideoJob job)
    {
        // After the end of the file (a failure) nobody takes the jobs, so they are not kept either.
        if (Result())
            return;
        {
            const std::scoped_lock lock(mutex_);
            if (std::holds_alternative<FrameJob>(job))
                waitingFrames_.fetch_add(1, std::memory_order_relaxed);
            jobs_.push_back(std::move(job));
        }
        wake_.notify_one();
    }
    void Stop() noexcept { thread_.request_stop(); }
    // After the end of the file the frames are not kept (Add), so there is always room: the frames that waited when
    // it failed are never taken off the count.
    [[nodiscard]] bool TakesFrame() const noexcept
    {
        return Result().has_value() || waitingFrames_.load(std::memory_order_relaxed) < MaxWaitingFrames;
    }
    [[nodiscard]] std::optional<VideoFileResult> Result() const noexcept
    {
        return finished_.load(std::memory_order_acquire) ? std::optional(result_) : std::nullopt;
    }
    [[nodiscard]] std::uint64_t WrittenFrames() const noexcept { return writtenFrames_.load(std::memory_order_relaxed); }

private:
    void Run(const std::stop_token& stop) noexcept
    {
        BackgroundWork work("write video file");
        // The game keeps its pace beside the encoding.
        static_cast<void>(SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL));
        VideoFileResult result = Failure(E_OUTOFMEMORY, "Write the video file");
        try
        {
            result = Write(stop);
        }
        // style-allow(catch): no memory, or a picture whose frame was lost, fails the file instead of ending the thread.
        catch (const std::exception&)
        {
        }
        if (result.outcome == VideoFileOutcome::Failed)
            work.Failed();
        if (result.outcome == VideoFileOutcome::Cancelled)
            work.Cancelled();
        result_ = result;
        finished_.store(true, std::memory_order_release);
        const std::scoped_lock lock(mutex_);
        jobs_.clear();
    }

    [[nodiscard]] VideoFileResult Write(const std::stop_token& stop)
    {
        const MediaRuntime runtime;
        if (FAILED(runtime.Result()))
            return Failure(runtime.Result(), "Start Media Foundation");
        // Declared before the encoder, which closes the file first.
        PendingFile file(settings_.path);
        if (const HRESULT made = file.CreateFolder(); FAILED(made))
            return Failure(made, "Create the video folder");
        VideoDetail::Mp4Encoder encoder;
        if (const auto failed = encoder.Open(file.TemporaryPath(), settings_))
            return Failure(failed->result, failed->step);
        while (std::optional<VideoJob> job = Take(stop))
        {
            if (std::holds_alternative<EndJob>(*job))
                return Complete(encoder, file);
            const bool frame = std::holds_alternative<FrameJob>(*job);
            const VideoDetail::EncodeStep failed = std::visit([&](const auto& kind) { return Encode(encoder, kind); }, *job);
            // The pictures go before their frame stops waiting, so the frame the caller draws next finds their buffers.
            job.reset();
            if (frame)
                CountWritten();
            if (failed)
                return Failure(failed->result, failed->step);
        }
        return {VideoFileOutcome::Cancelled, 0, {}};
    }

    [[nodiscard]] static VideoFileResult Complete(VideoDetail::Mp4Encoder& encoder, PendingFile& file)
    {
        if (const auto failed = encoder.Close())
            return Failure(failed->result, failed->step);
        if (const HRESULT renamed = file.Commit(); FAILED(renamed))
            return Failure(renamed, "Rename the video file into place");
        return {VideoFileOutcome::Saved, 0, {}};
    }

    // The next job, waiting for one; empty once a stop is requested.
    [[nodiscard]] std::optional<VideoJob> Take(const std::stop_token& stop)
    {
        std::unique_lock lock(mutex_);
        const bool ready = wake_.wait(lock, stop, [this] { return !jobs_.empty(); });
        if (!ready || stop.stop_requested())
            return std::nullopt;
        std::optional<VideoJob> job(std::move(jobs_.front()));
        jobs_.pop_front();
        return job;
    }

    [[nodiscard]] const FrameImage& Sized(const FrameImage& picture) const
    {
        if (WindowResolution{picture.Width(), picture.Height()} != settings_.size)
            FailContract("A video frame needs a picture of the file's size.");
        return picture;
    }
    [[nodiscard]] VideoDetail::EncodeStep Encode(VideoDetail::Mp4Encoder& encoder, const FrameJob& job)
    {
        const FrameImage& picture = Sized(job.picture.get());
        VideoDetail::RgbaView pixels{picture.Pixels(), picture.RowBytes()};
        if (job.over.valid())
        {
            Mix(picture, Sized(job.over.get()), job.share, mixed_);
            pixels = {mixed_, static_cast<std::uint32_t>(picture.Row(0).size())};
        }
        return encoder.WriteFrame(pixels);
    }
    void CountWritten() noexcept
    {
        writtenFrames_.fetch_add(1, std::memory_order_relaxed);
        waitingFrames_.fetch_sub(1, std::memory_order_relaxed);
    }
    [[nodiscard]] static VideoDetail::EncodeStep Encode(VideoDetail::Mp4Encoder& encoder, const SoundJob& job)
    {
        return encoder.WriteSound(job.samples);
    }
    // Write ends the file itself.
    [[nodiscard]] static VideoDetail::EncodeStep Encode(VideoDetail::Mp4Encoder&, const EndJob&) { return std::nullopt; }

    const VideoFileSettings settings_;
    // Guards jobs_.
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::deque<VideoJob> jobs_;
    std::atomic<std::size_t> waitingFrames_{};
    // Written once by the worker thread before finished_.
    VideoFileResult result_;
    std::atomic<bool> finished_{};
    std::atomic<std::uint64_t> writtenFrames_{};
    // The worker thread's own: the pixels of a mixed frame, kept for the next one.
    std::vector<std::uint8_t> mixed_;
    // Declared last: it is stopped and joined before the members it uses are destroyed.
    std::jthread thread_;
};

namespace
{
    // A picture whose frame was lost is completed too: reading it throws, which the worker reports as the file's failure.
    void RequireCompleted(const VideoPicture& picture)
    {
        if (!picture.valid() || picture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            FailContract("A video frame needs a completed picture.");
    }
}

VideoFileWriter::VideoFileWriter(VideoFileSettings settings)
{
    const bool sized = settings.size.width > 1 && settings.size.height > 1;
    const bool rated = settings.framesPerSecond != 0 && settings.soundSampleRate != 0;
    if (!sized || !rated)
        FailContract("A video file needs a frame size and its rates.");
    worker_ = std::make_unique<Worker>(std::move(settings));
}

VideoFileWriter::~VideoFileWriter() = default;

bool VideoFileWriter::TakesFrame() const noexcept
{
    return worker_->TakesFrame();
}

void VideoFileWriter::AddFrame(VideoPicture picture)
{
    RequireCompleted(picture);
    worker_->Add(FrameJob{std::move(picture), {}, 0.0F});
}

void VideoFileWriter::AddMixedFrame(VideoPicture from, VideoPicture to, const float share)
{
    RequireCompleted(from);
    RequireCompleted(to);
    worker_->Add(FrameJob{std::move(from), std::move(to), share});
}

void VideoFileWriter::AddSound(const std::span<const float> samples)
{
    if (samples.size() % VideoDetail::SoundChannels != 0)
        FailContract("The sound of a video needs whole stereo frames.");
    if (!samples.empty())
        worker_->Add(SoundJob{{samples.begin(), samples.end()}});
}

void VideoFileWriter::End()
{
    worker_->Add(EndJob{});
}

void VideoFileWriter::Cancel() noexcept
{
    worker_->Stop();
}

std::optional<VideoFileResult> VideoFileWriter::Result() const noexcept
{
    return worker_->Result();
}

std::uint64_t VideoFileWriter::WrittenFrames() const noexcept
{
    return worker_->WrittenFrames();
}

} // namespace PhantomCore

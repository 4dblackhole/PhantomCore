#include "Decode/PcmSourceLoad.h"

#include "Decode/AudioPcmDecoder.h"
#include "Processing/TimeStretch.h"
#include "System/BackgroundWork.h"

#include <chrono>
#include <cmath>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <utility>

namespace PhantomCore
{
namespace
{
    constexpr long double MicrosecondsPerSecond = 1'000'000;
    constexpr std::uint32_t MaxChannels = 32;

    // A decoded block needs a supported format, whole frames and the same format as the blocks before it.
    [[nodiscard]] bool IsValidBlock(const DecodedPcm& pcm, const std::uint32_t channels, const std::uint32_t rate,
                                    const std::size_t sampleCount) noexcept
    {
        if (!IsSupportedPcmFormat(channels, rate) || sampleCount % channels != 0)
            return false;
        const bool formatChanged = pcm.channels != channels || pcm.rate != rate;
        return pcm.rate == 0 || !formatChanged;
    }

    // Why a decoded block cannot join the source, or nothing when it can.
    [[nodiscard]] std::optional<std::string> RefuseBlock(const DecodedPcm& pcm, const std::uint32_t channels,
                                                         const std::uint32_t rate, const std::size_t sampleCount,
                                                         const std::size_t maxSamples)
    {
        if (!IsValidBlock(pcm, channels, rate, sampleCount))
            return "PCM source has an invalid or changing format.";
        if (sampleCount > maxSamples - pcm.samples.size())
            return "PCM source exceeds the backend's byte-length range.";
        return std::nullopt;
    }
}

bool IsSupportedPcmFormat(const std::uint32_t channels, const std::uint32_t rate) noexcept
{
    const bool supportedChannels = channels != 0 && channels <= MaxChannels;
    const bool supportedRate = rate != 0 && rate <= static_cast<std::uint32_t>(std::numeric_limits<int>::max());
    return supportedChannels && supportedRate;
}

std::uint64_t PcmDurationMicroseconds(const std::uint64_t frames, const std::uint32_t rate) noexcept
{
    return static_cast<std::uint64_t>(std::llround(static_cast<long double>(frames) * MicrosecondsPerSecond / rate));
}

bool IsAsyncLoadMode(const AudioLoadMode mode) noexcept
{
    const bool stream = mode == AudioLoadMode::StreamAsync || mode == AudioLoadMode::StreamAsyncAccurate;
    return stream || mode == AudioLoadMode::SampleAsync || mode == AudioLoadMode::StreamAsyncBuffered;
}

PcmSourceLoad::PcmSourceLoad(const std::filesystem::path& path, const bool async, const std::size_t maxSamples,
                             const double stretchRate, std::stop_token stop)
    : work_(std::async(async ? std::launch::async : std::launch::deferred,
                       [path, stop, maxSamples] { return Read(path, stop, maxSamples); })),
      maxSamples_(maxSamples), stretchRate_(stretchRate), stop_(std::move(stop))
{
}

PcmSourceLoad::Result PcmSourceLoad::Read(const std::filesystem::path& path, const std::stop_token stop,
                                          const std::size_t maxSamples)
{
    BackgroundWork work("read sound");
    DecodedPcm pcm;
    // A refused block stops the decoder through its own token; the clip's cancellation reaches the same token.
    std::stop_source refusal;
    const std::stop_callback cancelled(stop, [&refusal] { refusal.request_stop(); });
    std::optional<std::string> refused;
    std::optional<std::string> failed = TryDecodeAudioPcm(
        path, refusal.get_token(),
        [&](const std::uint32_t channels, const std::uint32_t rate, const std::span<const float> samples)
        {
            if (refused)
                return;
            refused = RefuseBlock(pcm, channels, rate, samples.size(), maxSamples);
            if (refused)
            {
                refusal.request_stop();
                return;
            }
            pcm.channels = channels;
            pcm.rate = rate;
            pcm.samples.insert(pcm.samples.end(), samples.begin(), samples.end());
        });
    if (refused)
        failed = std::move(refused);
    if (failed)
    {
        work.Failed();
        return std::move(*failed);
    }
    if (stop.stop_requested())
    {
        work.Cancelled();
        return Cancelled{};
    }
    if (pcm.samples.empty())
    {
        work.Failed();
        return std::string("PCM source contains no audio frames.");
    }
    return pcm;
}

PcmSourceLoad::Step PcmSourceLoad::Advance()
{
    if (work_.wait_for(std::chrono::seconds{0}) == std::future_status::timeout)
        return Working{};
    // The stopped worker returned no PCM, or finished (or failed) just before the request; nothing is published.
    // The future is ready, so releasing it neither waits nor rethrows a failure it may hold.
    if (stop_.stop_requested())
        return std::string(PcmLoadCancelledMessage);
    try
    {
        Result result = work_.get();
        // Only the clip's token stops a worker; either way nothing is published.
        if (std::holds_alternative<Cancelled>(result))
            return std::string(PcmLoadCancelledMessage);
        if (std::string* const failed = std::get_if<std::string>(&result))
            return std::move(*failed);
        DecodedPcm pcm = std::get<DecodedPcm>(std::move(result));
        if (stretching_)
            return Loaded{std::move(pcm), sourceDuration_};
        // The decoded source comes first: its duration is the clip's, and a stretch starts from it.
        const std::uint64_t frames = pcm.samples.size() / pcm.channels;
        sourceDuration_ = PcmDurationMicroseconds(frames, pcm.rate);
        if (stretchRate_ == 1.0)
            return Loaded{std::move(pcm), sourceDuration_};
        if (TimeStretchedFrames(frames, stretchRate_) > maxSamples_ / pcm.channels)
            return std::string("Time-stretched PCM exceeds the backend byte-length range.");
        StartStretch(std::move(pcm));
        return Working{};
    }
    // A source too large for memory fails this clip, as one too long for the backend does.
    // style-allow(catch): a worker's end, out of memory only
    catch (const std::bad_alloc& exception)
    {
        return std::string(exception.what());
    }
}

void PcmSourceLoad::StartStretch(DecodedPcm source)
{
    stretching_ = true;
    work_ = std::async(std::launch::async,
                       [pcm = std::move(source), rate = stretchRate_, stop = stop_]() mutable -> Result
                       {
                           BackgroundWork work("stretch sound");
                           auto stretched = TimeStretchPcm(pcm.samples, pcm.channels, pcm.rate, rate, stop);
                           if (!stretched)
                           {
                               work.Cancelled();
                               return Cancelled{};
                           }
                           pcm.samples = std::move(*stretched);
                           return std::move(pcm); // A captured copy is not moved implicitly.
                       });
}
} // namespace PhantomCore

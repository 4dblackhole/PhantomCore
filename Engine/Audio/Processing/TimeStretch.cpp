#include "TimeStretch.h"
#include <signalsmith-stretch/signalsmith-stretch.h>
#include <algorithm>
#include <cmath>

#include <Contract/ContractFailure.h>

namespace PhantomCore
{
namespace
{
    struct Input
    {
        std::span<const float> source;
        std::size_t channels, offset;
        struct Channel
        {
            const Input &input; // style-allow(reference-member): one read by the stretcher
            std::size_t channel;
            float operator[](int index) const
            {
                const auto frame = input.offset + static_cast<std::size_t>(index);
                return frame < input.source.size() / input.channels ? input.source[frame * input.channels + channel] : 0.0F;
            }
        };
        Channel operator[](int channel) const { return {*this, static_cast<std::size_t>(channel)}; }
    };
    // Views of the caller's output block for one process call.
    struct Output
    {
        // The block's interleaved samples, to the end of the caller's buffer.
        std::span<float> samples; std::size_t channels;
        struct Channel
        {
            // The block's samples, and where the channel's first one is.
            std::span<float> samples; std::size_t first, stride;
            float &operator[](int index) const { return samples[first + static_cast<std::size_t>(index) * stride]; }
        };
        Channel operator[](int channel) const { return {samples, static_cast<std::size_t>(channel), channels}; }
    };

    // Whole frames of 1..32 channels at a known sample rate.
    [[nodiscard]] bool IsValidSource(const std::span<const float> source, const std::uint32_t channels,
                                     const std::uint32_t sampleRate) noexcept
    {
        if (!channels || channels > 32 || !sampleRate)
            return false;
        return !source.empty() && source.size() % channels == 0;
    }

    [[nodiscard]] bool IsSupportedRate(const double rate) noexcept
    {
        return std::isfinite(rate) && rate >= 0.5 && rate <= 2.0;
    }
}
std::uint64_t TimeStretchedFrames(const std::uint64_t frames, const double playbackRate) noexcept
{
    return static_cast<std::uint64_t>(std::llround(static_cast<double>(frames) / playbackRate));
}

std::optional<std::vector<float>> TimeStretchPcm(const std::span<const float> source, const std::uint32_t channels,
                                                 const std::uint32_t sampleRate, const double rate,
                                                 const std::stop_token stop)
{
    if (!IsValidSource(source, channels, sampleRate))
        FailContract("PCM to time-stretch needs whole frames of 1..32 channels at a known sample rate.");
    if (!IsSupportedRate(rate))
        FailContract("The time-stretch rate must be 0.5..2.0.");
    if (stop.stop_requested())
        return std::nullopt;
    if (rate == 1.0)
        return std::vector<float>(source.begin(), source.end());
    const auto frames = source.size() / channels;
    const auto count = static_cast<std::size_t>(TimeStretchedFrames(frames, rate));
    signalsmith::stretch::SignalsmithStretch<float> stretch(0);
    stretch.presetDefault(static_cast<int>(channels), static_cast<float>(sampleRate));
    // Prime source lookahead, then remove precisely the documented output
    // latency. Intentional source silence is preserved; no energy-based trim.
    const auto lookahead = static_cast<std::size_t>(stretch.inputLatency());
    const auto latency = static_cast<std::size_t>(stretch.outputLatency());
    stretch.seek(Input{source, channels, 0}, static_cast<int>(lookahead), rate);
    std::vector<float> delayed((count + latency) * channels);
    std::size_t inputPosition = 0, outputPosition = 0;
    while (inputPosition < frames)
    {
        if (stop.stop_requested())
            return std::nullopt;
        const auto nextInput = std::min(inputPosition + 512, frames);
        const auto nextOutput = nextInput == frames ? count : static_cast<std::size_t>(std::llround(nextInput / rate));
        stretch.process(Input{source, channels, lookahead + inputPosition}, static_cast<int>(nextInput - inputPosition),
                        Output{std::span(delayed).subspan(outputPosition * channels), channels},
                        static_cast<int>(nextOutput - outputPosition));
        inputPosition = nextInput;
        outputPosition = nextOutput;
    }
    stretch.flush(Output{std::span(delayed).subspan(count * channels), channels}, static_cast<int>(latency),
                  static_cast<float>(rate));
    // Drop the output latency in place: the stretched PCM never exists twice.
    delayed.erase(delayed.begin(), delayed.begin() + static_cast<std::ptrdiff_t>(latency * channels));
    return delayed;
}

} // namespace PhantomCore

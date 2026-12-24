#pragma once
// Audio feature (internal): decoding a file into PCM on a worker and time-stretching it, for a clip of any backend.

#include "System/AudioPlayback.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <stop_token>
#include <string>
#include <variant>
#include <vector>

namespace PhantomCore
{
struct DecodedPcm
{
    std::uint32_t channels{}, rate{};
    // Interleaved.
    std::vector<float> samples;
};

inline constexpr const char* PcmLoadCancelledMessage = "PCM source loading was cancelled.";

// A format a backend plays: 1..32 channels and a rate an int holds.
[[nodiscard]] bool IsSupportedPcmFormat(std::uint32_t channels, std::uint32_t rate) noexcept;
// The length of `frames` at `rate`, rounded.
[[nodiscard]] std::uint64_t PcmDurationMicroseconds(std::uint64_t frames, std::uint32_t rate) noexcept;
// Whether the load mode leaves the caller before the source is decoded.
[[nodiscard]] bool IsAsyncLoadMode(AudioLoadMode mode) noexcept;

// One clip's load: a worker decodes the file, then (when a stretch rate other than 1 is set) another stretches the
// PCM. The clip polls Advance on the Client thread. The stop token is the clip's: once it is stopped nothing is
// published. Destroying the load waits for its worker, so stop the token first.
class PcmSourceLoad final
{
public:
    struct Working
    {
    };
    struct Loaded
    {
        // What to play: stretched when a rate was set.
        DecodedPcm pcm;
        // The duration of the decoded source, which is the clip's.
        std::uint64_t sourceDurationMicroseconds{};
    };
    // The reason is one of: the file could not be opened or decoded, its format is not played, it is too long for
    // the backend, the load was cancelled, or memory ran out.
    using Step = std::variant<Working, Loaded, std::string>;

    // async: the decoding starts on a worker now; otherwise it runs inside the first Advance. maxSamples is the most
    // samples one sound of the backend holds.
    PcmSourceLoad(const std::filesystem::path& path, bool async, std::size_t maxSamples, double stretchRate,
                  std::stop_token stop);

    // Takes a finished worker's result: starts the stretch after the decoding, and gives the PCM or the reason once.
    // Do not call it again after it gave either.
    [[nodiscard]] Step Advance();
    // True until Advance took the decoded source. The stretch rate can change only until then.
    [[nodiscard]] bool IsDecoding() const noexcept { return !stretching_; }
    void SetStretchRate(const double rate) noexcept { stretchRate_ = rate; }

private:
    struct Cancelled
    {
    };
    using Result = std::variant<DecodedPcm, Cancelled, std::string>;

    [[nodiscard]] static Result Read(const std::filesystem::path& path, std::stop_token stop, std::size_t maxSamples);
    void StartStretch(DecodedPcm source);

    std::future<Result> work_;
    bool stretching_{};
    std::uint64_t sourceDuration_{};
    std::size_t maxSamples_;
    double stretchRate_;
    std::stop_token stop_;
};
} // namespace PhantomCore

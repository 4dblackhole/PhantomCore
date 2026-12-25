#pragma once

#include "PhantomCore.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <variant>

// A reader of a made-up source that stops decoding at a frame the test chooses: as damaged data does (Failure says
// why) or as memory that runs out does (std::bad_alloc). No file decodes like this at will, so tests give it to a
// block stream in place of a file's reader. Every sample of a frame is that frame's value.
class StoppingPcm final : public PhantomCore::ISeekablePcm
{
public:
    enum class Ending { Failure, OutOfMemory };
    static constexpr const char* Reason = "The test's source stopped decoding.";

    StoppingPcm(const PhantomCore::PcmFormat& format, const std::uint64_t stopsAt, const Ending ending)
        : format_(format), stopsAt_(stopsAt), ending_(ending)
    {
    }
    [[nodiscard]] static float ValueAt(const std::uint64_t frame) noexcept
    {
        constexpr std::uint64_t Period = 1000;
        constexpr float Loudness = 0.25F;
        return Loudness * static_cast<float>(frame % Period) / static_cast<float>(Period);
    }

    [[nodiscard]] const PhantomCore::PcmFormat& Format() const noexcept override { return format_; }
    [[nodiscard]] std::size_t Read(const std::span<float> samples) override
    {
        const std::size_t wanted = samples.size() / format_.channels;
        std::size_t done = 0;
        while (done < wanted && next_ < format_.frames && !failure_)
        {
            if (next_ >= stopsAt_)
            {
                Stop();
                break;
            }
            for (std::uint32_t channel = 0; channel < format_.channels; ++channel)
                samples[done * format_.channels + channel] = ValueAt(next_);
            ++next_;
            ++done;
        }
        return done;
    }
    [[nodiscard]] bool Seek(const std::uint64_t frame) override
    {
        if (failure_ || frame > format_.frames)
            return false;
        next_ = frame;
        return true;
    }
    [[nodiscard]] const std::optional<std::string>& Failure() const noexcept override { return failure_; }

private:
    void Stop()
    {
        if (ending_ == Ending::OutOfMemory)
            throw std::bad_alloc();
        failure_ = Reason;
    }

    PhantomCore::PcmFormat format_;
    std::uint64_t stopsAt_{};
    Ending ending_{};
    std::uint64_t next_{};
    std::optional<std::string> failure_;
};

// What a block stream opens instead of a file: the reader above.
[[nodiscard]] inline PhantomCore::SeekablePcmOpener OpensStoppingPcm(const PhantomCore::PcmFormat& format,
                                                                      const std::uint64_t stopsAt,
                                                                      const StoppingPcm::Ending ending)
{
    return [=](const std::filesystem::path&, std::stop_token)
               -> std::variant<std::unique_ptr<PhantomCore::ISeekablePcm>, std::string> {
        return std::make_unique<StoppingPcm>(format, stopsAt, ending);
    };
}

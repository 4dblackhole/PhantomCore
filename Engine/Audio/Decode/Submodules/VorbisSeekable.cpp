#include "PcmDecoders.h"
#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>
#include <algorithm>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace PhantomCore
{
namespace
{
// stb_vorbis's own seek lands beside the frame in some files, so this decodes from the start again, or on from where
// it is, up to the frame: the same samples.
class VorbisSeekable final : public ISeekablePcm
{
public:
    VorbisSeekable(const std::filesystem::path& path, std::stop_token stop) : stop_(std::move(stop))
    {
        std::FILE* opened{};
        if (_wfopen_s(&opened, path.c_str(), L"rb") != 0 || opened == nullptr)
            // style-allow(throw): data that does not decode is a real error, as in the decoders beside this one
            throw std::runtime_error("Could not open the Ogg Vorbis file for PCM decoding.");
        file_.reset(opened);
        int error{};
        decoder_.reset(stb_vorbis_open_file(opened, 0, &error, nullptr));
        if (!decoder_)
            // style-allow(throw): data that does not decode is a real error, as in the decoders beside this one
            throw std::runtime_error("Ogg Vorbis PCM decoding could not open the stream (error " +
                                     std::to_string(error) + ").");
        const auto info = stb_vorbis_get_info(decoder_.get());
        if (info.channels <= 0 || info.channels > 32 || info.sample_rate == 0)
            // style-allow(throw): data that does not decode is a real error, as in the decoders beside this one
            throw std::runtime_error("Ogg Vorbis PCM decoding returned an invalid format.");
        format_ = {static_cast<std::uint32_t>(info.channels), info.sample_rate,
                   stb_vorbis_stream_length_in_samples(decoder_.get())};
    }
    [[nodiscard]] const PcmFormat& Format() const noexcept override { return format_; }
    [[nodiscard]] std::size_t Read(const std::span<float> samples) override
    {
        std::size_t done = 0;
        const std::size_t wanted = samples.size() / format_.channels;
        while (done < wanted && !stop_.stop_requested())
        {
            const auto rest = samples.subspan(done * format_.channels);
            const int frames = stb_vorbis_get_samples_float_interleaved(
                decoder_.get(), static_cast<int>(format_.channels), rest.data(), static_cast<int>(rest.size()));
            const int error = stb_vorbis_get_error(decoder_.get());
            if (frames < 0 || error != VORBIS__no_error)
                // style-allow(throw): data that does not decode is a real error, as in the decoders beside this one
                throw std::runtime_error("Ogg Vorbis PCM decoding failed (error " + std::to_string(error) + ").");
            if (frames == 0)
                break;
            done += static_cast<std::size_t>(frames);
            next_ += static_cast<std::uint64_t>(frames);
        }
        return done;
    }
    [[nodiscard]] bool Seek(const std::uint64_t frame) override
    {
        if (next_ > frame)
        {
            if (stb_vorbis_seek_start(decoder_.get()) == 0)
                return false;
            next_ = 0;
        }
        std::vector<float> skipped(SkipFrames * format_.channels);
        while (next_ < frame)
        {
            const auto part = static_cast<std::size_t>(std::min<std::uint64_t>(SkipFrames, frame - next_));
            if (Read(std::span{skipped}.first(part * format_.channels)) < part)
                return false;
        }
        return true;
    }

private:
    static constexpr std::size_t SkipFrames = 4096;
    std::stop_token stop_;
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_{nullptr, &std::fclose};
    std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)> decoder_{nullptr, &stb_vorbis_close};
    PcmFormat format_;
    std::uint64_t next_{};
};
} // namespace

std::unique_ptr<ISeekablePcm> OpenSeekableVorbis(const std::filesystem::path& path, std::stop_token stop)
{
    return std::make_unique<VorbisSeekable>(path, std::move(stop));
}

} // namespace PhantomCore

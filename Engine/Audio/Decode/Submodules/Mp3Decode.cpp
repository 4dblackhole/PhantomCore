#include "PcmDecoders.h"
#include <dr_mp3.h>

#include <memory>
#include <string>
#include <vector>

namespace PhantomCore
{
namespace
{
struct Uninitialize
{
    void operator()(drmp3* const decoder) const noexcept { drmp3_uninit(decoder); }
};
} // namespace

std::optional<std::string> DecodeMp3(const std::filesystem::path& path, const std::stop_token stop,
                                     const AudioPcmConsumer& consume)
{
    // On the heap: the codec state is larger than the worker's FFT/decoder stack budget.
    const auto state = std::make_unique<drmp3>();
    if (!drmp3_init_file_w(state.get(), path.c_str(), nullptr))
        return "MP3 PCM decoding could not open the stream.";
    // Uninitializes only a decoder whose init succeeded, before its memory goes.
    const std::unique_ptr<drmp3, Uninitialize> opened(state.get());
    drmp3& decoder = *state;
    if (decoder.channels == 0 || decoder.channels > 2 || decoder.sampleRate == 0)
        return "MP3 PCM decoding returned an invalid format.";

    consume(decoder.channels, decoder.sampleRate, {});
    constexpr std::size_t chunkFrames = 4096;
    std::vector<float> samples(chunkFrames * decoder.channels);
    while (!stop.stop_requested())
    {
        // dr_mp3 excludes the Xing/Info frame and LAME priming/end padding.
        const auto frames = drmp3_read_pcm_frames_f32(&decoder, chunkFrames, samples.data());
        if (frames == 0)
            break;
        if (frames > chunkFrames)
            return "MP3 PCM decoding returned an invalid frame count.";
        consume(decoder.channels, decoder.sampleRate,
                std::span{samples}.first(static_cast<std::size_t>(frames) * decoder.channels));
    }
    return std::nullopt;
}

} // namespace PhantomCore

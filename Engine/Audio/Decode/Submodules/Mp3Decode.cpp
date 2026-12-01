#include "PcmDecoders.h"
#include <dr_mp3.h>

#include <memory>
#include <stdexcept>
#include <vector>

namespace PhantomCore
{
namespace
{
// An opened dr_mp3 stream. The constructor throws when the file does not open, so the destructor
// uninitializes only a decoder whose init succeeded.
class Mp3Stream final
{
public:
    explicit Mp3Stream(const std::filesystem::path& path) : state_(std::make_unique<drmp3>())
    {
        if (!drmp3_init_file_w(state_.get(), path.c_str(), nullptr))
            throw std::runtime_error("MP3 PCM decoding could not open the stream.");
    }
    ~Mp3Stream() { drmp3_uninit(state_.get()); }
    Mp3Stream(const Mp3Stream&) = delete;
    Mp3Stream& operator=(const Mp3Stream&) = delete;

    [[nodiscard]] drmp3& Decoder() const noexcept { return *state_; }

private:
    // On the heap: the codec state is larger than the worker's FFT/decoder stack budget.
    const std::unique_ptr<drmp3> state_;
};
} // namespace

void DecodeMp3(const std::filesystem::path& path, const std::stop_token stop,
               const AudioPcmConsumer& consume)
{
    const Mp3Stream stream(path);
    drmp3& decoder = stream.Decoder();
    if (decoder.channels == 0 || decoder.channels > 2 || decoder.sampleRate == 0)
        throw std::runtime_error("MP3 PCM decoding returned an invalid format.");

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
            throw std::runtime_error("MP3 PCM decoding returned an invalid frame count.");
        consume(decoder.channels, decoder.sampleRate,
                std::span{samples}.first(static_cast<std::size_t>(frames) * decoder.channels));
    }
}

} // namespace PhantomCore

#include "Video/Mp4Encoder.h"

#include "Video/Nv12Conversion.h"

#include <Windows.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

namespace PhantomCore::VideoDetail
{
using Microsoft::WRL::ComPtr;

namespace
{
    // Media Foundation counts time in 100 ns.
    constexpr std::uint64_t UnitsPerSecond = 10'000'000;
    constexpr std::uint32_t SoundBits = 16;
    constexpr std::uint32_t SoundBlock = SoundChannels * SoundBits / 8;
    // The most the AAC encoder of Windows gives stereo: 192 kbps.
    constexpr std::uint32_t SoundBytesPerSecond = 24'000;
    // Seconds between the frames a player can start from when the viewer seeks.
    constexpr std::uint32_t KeyFrameSeconds = 2;

    [[nodiscard]] LONGLONG TimeOf(const std::uint64_t index, const std::uint32_t rate) noexcept
    {
        return static_cast<LONGLONG>(index * UnitsPerSecond / rate);
    }

    // Runs the calls of one step until one fails.
    class Steps
    {
    public:
        explicit Steps(const std::string_view step) noexcept : step_(step) {}
        template <class Call> Steps& Then(Call&& call)
        {
            if (SUCCEEDED(result_))
                result_ = call();
            return *this;
        }
        [[nodiscard]] EncodeStep Outcome() const noexcept
        {
            return FAILED(result_) ? EncodeStep(EncodeFailure{result_, step_}) : std::nullopt;
        }

    private:
        std::string_view step_;
        HRESULT result_{S_OK};
    };

    // A sample of `bytes` bytes that `fill` writes.
    template <class Fill>
    [[nodiscard]] HRESULT MakeSample(const std::size_t bytes, const LONGLONG start, const LONGLONG end, Fill&& fill,
        ComPtr<IMFSample>& sample)
    {
        ComPtr<IMFMediaBuffer> buffer;
        BYTE* data{};
        const auto size = static_cast<DWORD>(bytes);
        HRESULT result = MFCreateMemoryBuffer(size, &buffer);
        if (SUCCEEDED(result))
            result = buffer->Lock(&data, nullptr, nullptr);
        if (FAILED(result))
            return result;
        fill(data);
        static_cast<void>(buffer->Unlock());
        result = buffer->SetCurrentLength(size);
        if (SUCCEEDED(result))
            result = MFCreateSample(&sample);
        if (SUCCEEDED(result))
            result = sample->AddBuffer(buffer.Get());
        if (SUCCEEDED(result))
            result = sample->SetSampleTime(start);
        if (SUCCEEDED(result))
            result = sample->SetSampleDuration(end - start);
        return result;
    }

    // What the picture is, for the encoder's input and output alike.
    [[nodiscard]] HRESULT DescribePicture(IMFMediaType& type, const GUID& format, const std::uint32_t width,
        const std::uint32_t height, const std::uint32_t framesPerSecond)
    {
        Steps steps({});
        steps.Then([&] { return type.SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); })
            .Then([&] { return type.SetGUID(MF_MT_SUBTYPE, format); })
            .Then([&] { return type.SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive); })
            .Then([&] { return MFSetAttributeSize(&type, MF_MT_FRAME_SIZE, width, height); })
            .Then([&] { return MFSetAttributeRatio(&type, MF_MT_FRAME_RATE, framesPerSecond, 1); })
            .Then([&] { return MFSetAttributeRatio(&type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1); })
            // The colours of Nv12Conversion.
            .Then([&] {
                return type.SetUINT32(MF_MT_YUV_MATRIX, UsesHdColors(height) ? MFVideoTransferMatrix_BT709
                                                                             : MFVideoTransferMatrix_BT601);
            })
            .Then([&] { return type.SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709); })
            .Then([&] { return type.SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709); })
            .Then([&] { return type.SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235); });
        const EncodeStep outcome = steps.Outcome();
        return outcome ? outcome->result : S_OK;
    }

    [[nodiscard]] HRESULT DescribeSound(
        IMFMediaType& type, const GUID& format, const std::uint32_t sampleRate, const std::uint32_t bytesPerSecond)
    {
        Steps steps({});
        steps.Then([&] { return type.SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); })
            .Then([&] { return type.SetGUID(MF_MT_SUBTYPE, format); })
            .Then([&] { return type.SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, SoundBits); })
            .Then([&] { return type.SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, sampleRate); })
            .Then([&] { return type.SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, SoundChannels); })
            .Then([&] { return type.SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bytesPerSecond); });
        const EncodeStep outcome = steps.Outcome();
        return outcome ? outcome->result : S_OK;
    }
}

EncodeStep Mp4Encoder::Open(const std::filesystem::path& path, const VideoFileSettings& settings)
{
    sourceWidth_ = settings.size.width;
    width_ = settings.size.width & ~1U;
    height_ = settings.size.height & ~1U;
    framesPerSecond_ = settings.framesPerSecond;
    soundSampleRate_ = settings.soundSampleRate;
    ComPtr<IMFAttributes> attributes;
    Steps steps("Create the video file");
    steps.Then([&] { return MFCreateAttributes(&attributes, 1); })
        // Named, because the temporary file does not end in .mp4.
        .Then([&] { return attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4); })
        .Then([&] { return MFCreateSinkWriterFromURL(path.c_str(), nullptr, attributes.Get(), &writer_); });
    if (auto failed = steps.Outcome())
        return failed;
    if (auto failed = AddVideoStream(settings))
        return failed;
    if (auto failed = AddSoundStream(settings))
        return failed;
    return Steps("Start the encoders").Then([&] { return writer_->BeginWriting(); }).Outcome();
}

EncodeStep Mp4Encoder::AddVideoStream(const VideoFileSettings& settings)
{
    ComPtr<IMFMediaType> output, input;
    ComPtr<IMFAttributes> encoding;
    Steps steps("Prepare the H.264 encoder");
    steps.Then([&] { return MFCreateMediaType(&output); })
        .Then([&] { return DescribePicture(*output.Get(), MFVideoFormat_H264, width_, height_, framesPerSecond_); })
        .Then([&] { return output->SetUINT32(MF_MT_AVG_BITRATE, settings.videoBitsPerSecond); })
        .Then([&] { return output->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High); })
        .Then([&] { return writer_->AddStream(output.Get(), &videoStream_); })
        .Then([&] { return MFCreateMediaType(&input); })
        .Then([&] { return DescribePicture(*input.Get(), MFVideoFormat_NV12, width_, height_, framesPerSecond_); })
        .Then([&] { return MFCreateAttributes(&encoding, 2); })
        // Without frames that refer to later ones the first frame is shown at time 0, with the sound.
        .Then([&] { return encoding->SetUINT32(CODECAPI_AVEncMPVDefaultBPictureCount, 0); })
        .Then([&] { return encoding->SetUINT32(CODECAPI_AVEncMPVGOPSize, KeyFrameSeconds * framesPerSecond_); })
        .Then([&] { return writer_->SetInputMediaType(videoStream_, input.Get(), encoding.Get()); });
    return steps.Outcome();
}

EncodeStep Mp4Encoder::AddSoundStream(const VideoFileSettings& settings)
{
    ComPtr<IMFMediaType> output, input;
    Steps steps("Prepare the AAC encoder");
    steps.Then([&] { return MFCreateMediaType(&output); })
        .Then([&] {
            return DescribeSound(*output.Get(), MFAudioFormat_AAC, settings.soundSampleRate, SoundBytesPerSecond);
        })
        .Then([&] { return writer_->AddStream(output.Get(), &soundStream_); })
        .Then([&] { return MFCreateMediaType(&input); })
        .Then([&] {
            return DescribeSound(
                *input.Get(), MFAudioFormat_PCM, settings.soundSampleRate, settings.soundSampleRate * SoundBlock);
        })
        .Then([&] { return input->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, SoundBlock); })
        .Then([&] { return writer_->SetInputMediaType(soundStream_, input.Get(), nullptr); });
    return steps.Outcome();
}

EncodeStep Mp4Encoder::WriteFrame(const std::span<const std::uint8_t> rgba)
{
    ComPtr<IMFSample> sample;
    const std::size_t bytes = Nv12Bytes(width_, height_);
    Steps steps("Write a video frame");
    steps.Then([&] {
             return MakeSample(bytes, TimeOf(frames_, framesPerSecond_), TimeOf(frames_ + 1, framesPerSecond_),
                 [&](BYTE* const data) { ConvertToNv12({rgba, sourceWidth_}, width_, height_, {data, bytes}); }, sample);
         })
        .Then([&] { return writer_->WriteSample(videoStream_, sample.Get()); });
    ++frames_;
    return steps.Outcome();
}

EncodeStep Mp4Encoder::WriteSound(const std::span<const float> samples)
{
    const std::uint64_t count = samples.size() / SoundChannels;
    if (count == 0)
        return std::nullopt;
    ComPtr<IMFSample> sample;
    Steps steps("Write the sound");
    steps.Then([&] {
             return MakeSample(static_cast<std::size_t>(count) * SoundBlock, TimeOf(soundFrames_, soundSampleRate_),
                 TimeOf(soundFrames_ + count, soundSampleRate_),
                 [&](BYTE* const data) {
                     constexpr float Full = 32767.0F;
                     auto* const target = reinterpret_cast<std::int16_t*>(data);
                     const auto whole = samples.first(static_cast<std::size_t>(count) * SoundChannels);
                     std::transform(whole.begin(), whole.end(), target, [](const float value) {
                         return static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0F, 1.0F) * Full));
                     });
                 },
                 sample);
         })
        .Then([&] { return writer_->WriteSample(soundStream_, sample.Get()); });
    soundFrames_ += count;
    return steps.Outcome();
}

EncodeStep Mp4Encoder::Close()
{
    const EncodeStep outcome = Steps("Complete the video file").Then([&] { return writer_->Finalize(); }).Outcome();
    writer_.Reset();
    return outcome;
}
} // namespace PhantomCore::VideoDetail

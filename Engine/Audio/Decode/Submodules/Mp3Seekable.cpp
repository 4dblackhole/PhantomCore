#include "PcmDecoders.h"
#include <dr_mp3.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace PhantomCore
{
namespace
{
using FileHandle = std::unique_ptr<std::FILE, decltype(&std::fclose)>;

// What the decoder reads from. Stopped, it reads as if the file ended, so no call of the decoder runs on.
struct Mp3Source
{
    FileHandle file{nullptr, &std::fclose};
    std::stop_token stop;
};
std::size_t ReadSource(void* const source, void* const buffer, const std::size_t bytes)
{
    const auto& from = *static_cast<const Mp3Source*>(source);
    return from.stop.stop_requested() ? 0 : std::fread(buffer, 1, bytes, from.file.get());
}
drmp3_bool32 SeekSource(void* const source, const int offset, const drmp3_seek_origin origin)
{
    const int from = origin == DRMP3_SEEK_SET ? SEEK_SET : origin == DRMP3_SEEK_CUR ? SEEK_CUR : SEEK_END;
    return _fseeki64(static_cast<const Mp3Source*>(source)->file.get(), offset, from) == 0;
}
drmp3_bool32 TellSource(void* const source, drmp3_int64* const cursor)
{
    *cursor = _ftelli64(static_cast<const Mp3Source*>(source)->file.get());
    return *cursor >= 0;
}

// dr_mp3's own seek lands up to a frame and the codec delay away from where decoding from the start would be, so
// this decodes forward from a saved state of the decoder instead: the same samples, from at most one interval before.
class Mp3Seekable final : public ISeekablePcm
{
public:
    Mp3Seekable(FileHandle file, std::stop_token stop) : source_{std::move(file), std::move(stop)} {}
    // Why the file does not open as MP3; nothing once it is ready to read. The decoder reads through source_, so it
    // starts once this reader has its place.
    [[nodiscard]] std::optional<std::string> Open()
    {
        if (!drmp3_init(decoder_.get(), &ReadSource, &SeekSource, &TellSource, nullptr, &source_, nullptr))
            return "MP3 PCM decoding could not open the stream.";
        opened_.reset(decoder_.get());
        if (decoder_->channels == 0 || decoder_->channels > 2 || decoder_->sampleRate == 0)
            return "MP3 PCM decoding returned an invalid format.";
        format_ = {decoder_->channels, decoder_->sampleRate, drmp3_get_pcm_frame_count(decoder_.get())};
        interval_ = static_cast<std::uint64_t>(format_.rate) * CheckpointSeconds;
        SaveCheckpoint();
        return std::nullopt;
    }
    [[nodiscard]] const PcmFormat& Format() const noexcept override { return format_; }
    [[nodiscard]] std::size_t Read(const std::span<float> samples) override
    {
        std::size_t done = 0;
        const std::size_t wanted = samples.size() / format_.channels;
        while (done < wanted && !source_.stop.stop_requested() && !failure_)
        {
            // A checkpoint is saved between two reads, so a read ends where the next one is due.
            const std::uint64_t toCheckpoint = interval_ - next_ % interval_;
            const auto part = static_cast<std::size_t>(std::min<std::uint64_t>(wanted - done, toCheckpoint));
            const auto frames = static_cast<std::size_t>(drmp3_read_pcm_frames_f32(
                decoder_.get(), part, samples.subspan(done * format_.channels).data()));
            next_ += frames;
            done += frames;
            if (frames < part)
                break;
            SaveCheckpoint();
        }
        return done;
    }
    [[nodiscard]] bool Seek(const std::uint64_t frame) override
    {
        const auto reached = std::min<std::uint64_t>(frame / interval_, checkpoints_.size() - 1);
        const std::uint64_t from = reached * interval_;
        // Going on from where the decoder is can be shorter than going back to the checkpoint.
        const bool back = next_ > frame || next_ < from;
        if (back && !Restore(checkpoints_[static_cast<std::size_t>(reached)], from))
            return false;
        std::vector<float> skipped(SkipFrames * format_.channels);
        while (next_ < frame)
        {
            const auto part = static_cast<std::size_t>(std::min<std::uint64_t>(SkipFrames, frame - next_));
            if (Read(std::span{skipped}.first(part * format_.channels)) < part)
                return false;
        }
        return true;
    }
    [[nodiscard]] const std::optional<std::string>& Failure() const noexcept override { return failure_; }

private:
    static constexpr std::uint64_t CheckpointSeconds = 30;
    static constexpr std::size_t SkipFrames = 4096;
    struct Uninitialize
    {
        void operator()(drmp3* const decoder) const noexcept { drmp3_uninit(decoder); }
    };
    // Everything the decoder needs to go on from a frame: its state, the bytes it read ahead and the file position.
    struct Checkpoint
    {
        std::unique_ptr<drmp3> state;
        std::vector<drmp3_uint8> data;
        long long cursor{};
    };
    static_assert(std::is_trivially_copyable_v<drmp3>);

    void SaveCheckpoint()
    {
        if (next_ != checkpoints_.size() * interval_)
            return;
        Checkpoint saved{std::make_unique<drmp3>(*decoder_), {}, _ftelli64(source_.file.get())};
        // What is read ahead starts after the bytes already used.
        if (decoder_->pData != nullptr)
            saved.data.assign(decoder_->pData, decoder_->pData + decoder_->dataConsumed + decoder_->dataSize);
        checkpoints_.push_back(std::move(saved));
    }
    // False, with the reader failed, when the file does not go back there.
    [[nodiscard]] bool Restore(const Checkpoint& saved, const std::uint64_t frame)
    {
        // The decoder keeps its own buffer, which only grows, so what was read ahead then fits it now.
        drmp3_uint8* const buffer = decoder_->pData;
        const std::size_t capacity = decoder_->dataCapacity;
        if (saved.data.size() > capacity || _fseeki64(source_.file.get(), saved.cursor, SEEK_SET) != 0)
        {
            failure_ = "MP3 PCM decoding could not go back.";
            return false;
        }
        *decoder_ = *saved.state;
        decoder_->pData = buffer;
        decoder_->dataCapacity = capacity;
        if (!saved.data.empty())
            std::memcpy(buffer, saved.data.data(), saved.data.size());
        next_ = frame;
        return true;
    }

    Mp3Source source_;
    // On the heap: the codec state is larger than the worker's decoder stack budget.
    const std::unique_ptr<drmp3> decoder_ = std::make_unique<drmp3>();
    // Uninitializes decoder_ once it was initialized, before its memory goes.
    std::unique_ptr<drmp3, Uninitialize> opened_;
    PcmFormat format_;
    std::uint64_t interval_{}, next_{};
    // One every CheckpointSeconds from the start, as far as was decoded.
    std::vector<Checkpoint> checkpoints_;
    std::optional<std::string> failure_;
};
} // namespace

std::variant<std::unique_ptr<ISeekablePcm>, std::string> OpenSeekableMp3(const std::filesystem::path& path,
                                                                        std::stop_token stop)
{
    std::FILE* opened{};
    if (_wfopen_s(&opened, path.c_str(), L"rb") != 0 || opened == nullptr)
        return "Could not open the MP3 file for PCM decoding.";
    auto reader = std::make_unique<Mp3Seekable>(FileHandle(opened, &std::fclose), std::move(stop));
    if (std::optional<std::string> failed = reader->Open())
        return std::move(*failed);
    return reader;
}

} // namespace PhantomCore

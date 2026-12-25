#include "PcmBlockStream.h"
#include "System/BackgroundWork.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <new>
#include <utility>

namespace PhantomCore
{
namespace
{
    constexpr std::size_t ChunkFrames = 4096;
    using Clock = std::chrono::steady_clock;
    // Real seconds each second of source may take when it is not needed at once.
    constexpr double Pace = PcmBlockStream::FillSeconds / PcmBlockStream::BlockSeconds;
    // A short source (tests) keeps its lead and ready parts inside a block.
    constexpr std::uint64_t SmallestShare = 4;

    std::uint64_t ToFrames(const double seconds, const std::uint32_t rate)
    {
        return std::max<std::uint64_t>(1, static_cast<std::uint64_t>(seconds * rate));
    }
}

PcmBlockStream::PcmBlockStream(std::filesystem::path path, const double blockSeconds, SeekablePcmOpener open)
    : path_(std::move(path)), blockSeconds_(blockSeconds),
      open_(open ? std::move(open) : SeekablePcmOpener{&OpenSeekablePcm}),
      worker_([this](const std::stop_token& stop) { Run(stop); })
{
}

PcmBlockStream::~PcmBlockStream() = default;

PcmBlockStream::State PcmBlockStream::Current()
{
    const std::lock_guard lock(mutex_);
    return state_;
}

void PcmBlockStream::Run(const std::stop_token& stop)
{
    // Of normal priority: a lower one gets no turn while every core is busy, and the sound would break off. Pieces are
    // short and spread out, so nothing else waits for them.
    BackgroundWork work("stream sound in blocks");
    const auto publish = [this](State state) {
        const std::lock_guard lock(mutex_);
        state_ = std::move(state);
    };
    try
    {
        auto opened = open_(path_, stop);
        if (std::string* const reason = std::get_if<std::string>(&opened))
        {
            work.Failed();
            publish(std::move(*reason));
            return;
        }
        const auto& reader = std::get<std::unique_ptr<ISeekablePcm>>(opened);
        // A few files say they hold nothing. Their length is known only once the whole is decoded.
        const PcmFormat format = reader ? reader->Format() : PcmFormat{};
        if (format.frames == 0)
        {
            publish(Unsupported{});
            return;
        }
        {
            const std::lock_guard lock(mutex_);
            blockFrames_ = std::min(ToFrames(blockSeconds_, format.rate), format.frames);
            leadFrames_ = std::min(ToFrames(LeadSeconds, format.rate), blockFrames_ / SmallestShare);
            readyFrames_ = std::min(ToFrames(ReadySeconds, format.rate), blockFrames_ / SmallestShare);
            neededFrames_ = blockFrames_;
            state_ = format;
        }
        if (std::optional<std::string> failed = Load(*reader, stop))
        {
            work.Failed();
            publish(std::move(*failed));
        }
    }
    // Blocks that do not fit in memory are this stream's state, as a file that does not decode is.
    // style-allow(catch): the worker's end, out of memory only
    catch (const std::bad_alloc& exception)
    {
        work.Failed();
        publish(std::string(exception.what()));
    }
}

std::optional<std::string> PcmBlockStream::Load(ISeekablePcm& reader, const std::stop_token& stop)
{
    const std::uint32_t channels = reader.Format().channels;
    const auto rest = [rate = reader.Format().rate](const std::size_t frames) {
        return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(Pace * static_cast<double>(frames) / rate));
    };
    // The frame the reader gives next; empty after the source ended before it says.
    std::optional<std::uint64_t> next = 0;
    // When the next piece that is not needed at once is due. Counted on from the piece before, so a late wake-up is
    // made up for and the pace holds.
    Clock::time_point due = Clock::now();
    while (!stop.stop_requested())
    {
        std::optional<Fill> fill;
        {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, stop, [&] {
                fill = NextFill();
                return fill.has_value();
            });
        }
        if (!fill)
            return std::nullopt;
        Block& block = blocks_[fill->block];
        if (!block.samples)
            block.samples = std::make_unique_for_overwrite<float[]>(static_cast<std::size_t>(blockFrames_) * channels);
        const std::span target{block.samples.get() + static_cast<std::size_t>(fill->offset) * channels,
                               fill->count * channels};
        const bool there = next == fill->first || reader.Seek(fill->first);
        const std::size_t read = there ? reader.Read(target) : 0;
        if (stop.stop_requested())
            return std::nullopt;
        if (reader.Failure())
            return reader.Failure();
        // The rest of a file that holds less than it says is silence, as after the end of any source.
        std::ranges::fill(target.subspan(read * channels), 0.0F);
        next = read < fill->count ? std::nullopt : std::optional{fill->first + read};
        {
            const std::lock_guard lock(mutex_);
            block.filled += fill->count;
            if (IsThere(position_))
                neededFrames_ = readyFrames_;
        }
        changed_.notify_all();
        if (fill->urgent)
        {
            due = Clock::now();
            continue;
        }
        due += rest(fill->count);
        // A request for another place ends the rest.
        std::unique_lock lock(mutex_);
        static_cast<void>(changed_.wait_until(lock, stop, due, [this] { return !IsThere(position_); }));
    }
    return std::nullopt;
}

std::optional<std::size_t> PcmBlockStream::BlockAt(const std::uint64_t frame) const noexcept
{
    for (std::size_t index = 0; index < blocks_.size(); ++index)
        if (blocks_[index].Covers(frame))
            return index;
    return std::nullopt;
}

void PcmBlockStream::Begin(const std::size_t block, const std::uint64_t first)
{
    blocks_[block].first = first;
    blocks_[block].frames = std::min(blockFrames_, std::get<PcmFormat>(state_).frames - first);
    blocks_[block].filled = 0;
}

PcmBlockStream::Fill PcmBlockStream::Piece(const std::size_t block) const
{
    const Block& target = blocks_[block];
    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(ChunkFrames, target.frames - target.filled));
    return {block, target.filled, *target.first + target.filled, count, !IsThere(position_)};
}

std::optional<PcmBlockStream::Fill> PcmBlockStream::NextFill()
{
    const std::uint64_t total = std::get<PcmFormat>(state_).frames;
    if (position_ >= total)
        return std::nullopt;
    auto current = BlockAt(position_);
    if (!current)
    {
        // Nothing holds the place, so what both hold is of no use.
        current = 0;
        blocks_[1].first.reset();
        Begin(*current, position_ > leadFrames_ ? position_ - leadFrames_ : 0);
    }
    const Block& block = blocks_[*current];
    if (block.filled < block.frames)
        return Piece(*current);
    const std::uint64_t end = *block.first + block.frames;
    if (end >= total)
        return std::nullopt;
    const std::size_t other = 1 - *current;
    if (blocks_[other].first != end)
        Begin(other, end);
    if (blocks_[other].filled < blocks_[other].frames)
        return Piece(other);
    return std::nullopt;
}

void PcmBlockStream::Request(const std::uint64_t frame)
{
    {
        const std::lock_guard lock(mutex_);
        position_ = frame;
        arriving_ = true;
    }
    changed_.notify_all();
}

void PcmBlockStream::Arrive(const std::uint64_t frame)
{
    {
        const std::lock_guard lock(mutex_);
        position_ = frame;
        arriving_ = false;
    }
    changed_.notify_all();
}

bool PcmBlockStream::IsThere(const std::uint64_t frame) const
{
    const PcmFormat* const format = std::get_if<PcmFormat>(&state_);
    if (format == nullptr)
        return false;
    const std::uint64_t needed = std::min(frame + neededFrames_, format->frames);
    for (std::uint64_t at = frame; at < needed;)
    {
        const auto index = BlockAt(at);
        if (!index)
            return false;
        const Block& block = blocks_[*index];
        const std::uint64_t filledTo = *block.first + block.filled;
        const bool more = filledTo > at;
        if (!more || (filledTo < needed && block.filled < block.frames))
            return false;
        at = filledTo;
    }
    return true;
}

bool PcmBlockStream::Available(const std::uint64_t frame)
{
    const std::lock_guard lock(mutex_);
    return IsThere(frame);
}

std::size_t PcmBlockStream::Read(const std::uint64_t frame, const std::span<float> samples)
{
    std::size_t done = 0;
    {
        const std::lock_guard lock(mutex_);
        const PcmFormat* const format = std::get_if<PcmFormat>(&state_);
        if (format == nullptr)
            return 0;
        const std::size_t wanted = samples.size() / format->channels;
        while (done < wanted)
        {
            const std::uint64_t at = frame + done;
            const auto index = BlockAt(at);
            if (!index)
                break;
            const Block& block = blocks_[*index];
            const std::uint64_t offset = at - *block.first;
            if (offset >= block.filled)
                break;
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(wanted - done, block.filled - offset));
            std::memcpy(samples.subspan(done * format->channels).data(),
                        block.samples.get() + static_cast<std::size_t>(offset) * format->channels,
                        count * format->channels * sizeof(float));
            done += count;
        }
        if (!arriving_)
        {
            position_ = frame + done;
            if (done < wanted && position_ < format->frames)
                ++underruns_;
        }
    }
    changed_.notify_all();
    return done;
}

std::uint64_t PcmBlockStream::Underruns()
{
    const std::lock_guard lock(mutex_);
    return underruns_;
}

} // namespace PhantomCore

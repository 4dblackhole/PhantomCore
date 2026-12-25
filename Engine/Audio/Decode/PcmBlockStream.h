#pragma once

#include "Decode/SeekablePcm.h"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <variant>

namespace PhantomCore
{
// A long source as two blocks of PCM: one is read (played) while a worker slowly fills the other with what follows,
// and they change places at the end of each. Only the blocks are in memory. The first block is filled at full speed
// before anything counts as there; then the next one comes slowly. Reading somewhere else fills a block from shortly
// before there, of which only the next seconds are waited for.
// The source can stop loading after its format is known (data that does not decode, a block that does not fit in
// memory). Then Current gives the reason from there on, nothing is Available and Read gives no frames: who plays the
// stream keeps asking Current.
class PcmBlockStream final
{
public:
    // Seconds of one block, kept before a position read from anew, and needed after one read later than the
    // first block before it counts as there.
    static constexpr double BlockSeconds = 360.0, LeadSeconds = 10.0, ReadySeconds = 2.0;
    // What is not needed at once is spread out evenly: a whole block takes this long (user decision 12-03), so no
    // frame of the game notices it. Still several times faster than any playback rate reads it.
    static constexpr double FillSeconds = 60.0;

    struct Opening
    {
    };
    // The codec cannot be read in blocks or the file does not say its length; nothing of this stream is of use.
    struct Unsupported
    {
    };
    // Opening, the format while the source loads, or why it does not (a string: the file does not open or decode, at
    // its start or later).
    using State = std::variant<Opening, PcmFormat, Unsupported, std::string>;

    // blockSeconds: for tests, which have no source of many minutes. open: what makes the file's reader; empty is
    // OpenSeekablePcm.
    explicit PcmBlockStream(std::filesystem::path path, double blockSeconds = BlockSeconds, SeekablePcmOpener open = {});
    // Stops the worker, waits for the piece it is decoding and frees the blocks.
    ~PcmBlockStream();
    PcmBlockStream(const PcmBlockStream&) = delete;
    PcmBlockStream& operator=(const PcmBlockStream&) = delete;

    [[nodiscard]] State Current();
    // Reading goes on at `frame`. Until Arrive, reads elsewhere (what a player still has in flight) load nothing.
    void Request(std::uint64_t frame);
    // Whether what is needed from there (the whole first block, later ReadySeconds) or the rest of the source is in
    // memory.
    [[nodiscard]] bool Available(std::uint64_t frame);
    // The player reads on from there now.
    void Arrive(std::uint64_t frame);
    // Copies the frames from there that are in memory and returns how many; whole frames only.
    [[nodiscard]] std::size_t Read(std::uint64_t frame, std::span<float> samples);
    // Reads that found fewer frames than they asked for before the source's end.
    [[nodiscard]] std::uint64_t Underruns();

private:
    struct Block
    {
        std::unique_ptr<float[]> samples; // blockFrames_ frames, made once and reused
        // Empty while the block holds no part of the source.
        std::optional<std::uint64_t> first;
        std::uint64_t frames{}, filled{};

        [[nodiscard]] bool Covers(const std::uint64_t frame) const noexcept
        {
            return first && frame >= *first && frame < *first + frames;
        }
    };
    // One piece to decode: `count` frames of the source from `first` into a block at `offset`.
    struct Fill
    {
        std::size_t block{};
        std::uint64_t offset{}, first{};
        std::size_t count{};
        bool urgent{};
    };
    void Run(const std::stop_token& stop);
    // Fills blocks until stopped; why the data stopped decoding, if it did.
    [[nodiscard]] std::optional<std::string> Load(ISeekablePcm& reader, const std::stop_token& stop);
    // Call the rest with mutex_ held. NextFill gives a block to other frames when one is needed; nothing when what
    // follows is all there.
    [[nodiscard]] std::optional<Fill> NextFill();
    [[nodiscard]] Fill Piece(std::size_t block) const;
    [[nodiscard]] std::optional<std::size_t> BlockAt(std::uint64_t frame) const noexcept;
    void Begin(std::size_t block, std::uint64_t first);
    [[nodiscard]] bool IsThere(std::uint64_t frame) const;

    const std::filesystem::path path_;
    const double blockSeconds_;
    const SeekablePcmOpener open_;
    // Guards everything below it but the worker. Samples are written outside it: only the filled part of a block is
    // read, and only the worker writes past that part or gives the block to other frames, which it does holding it.
    std::mutex mutex_;
    std::condition_variable_any changed_;
    State state_;
    // neededFrames_: after a position before it counts as there; a block until the first is there, then readyFrames_.
    std::uint64_t blockFrames_{}, leadFrames_{}, readyFrames_{}, neededFrames_{};
    std::array<Block, 2> blocks_;
    std::uint64_t position_{};
    bool arriving_{};
    std::uint64_t underruns_{};
    // Declared last: it uses everything above, so it stops first.
    std::jthread worker_;
};

} // namespace PhantomCore

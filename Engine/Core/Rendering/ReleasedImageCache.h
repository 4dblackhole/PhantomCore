#pragma once

#include "Rendering/ImageFileStamp.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace PhantomCore
{
// How much a renderer keeps of the file images nobody uses any more. No images (the default) keeps nothing.
struct ReleasedImageLimits final
{
    std::size_t images{};
    std::uint64_t bytes{};
};

// The file images a renderer keeps after their last user let go, so the same file drawn again is not read again. This
// is the policy alone: which image is the oldest, which one answers a request, which one its file outdated. It knows
// neither the GPU nor the file system nor frames; a slot is a number it hands back.
//
// The oldest entry is the one kept longest ago; an entry taken and kept again is the newest. Only the constructor
// allocates: every other operation is noexcept and moves entries (and their path strings) in and out. A search looks
// at every entry once.
class ReleasedImageCache final
{
public:
    struct Entry final
    {
        std::wstring path;     // The image's key (Visual2DDetail::ImageCacheKey of its path).
        std::uint32_t step{};  // The size step it was read at (ImageFitStep).
        bool reduced{};        // The read came out smaller than the file (TextureInfo::reduced).
        std::uint64_t slot{};  // The renderer's slot that holds the texture.
        std::uint64_t bytes{}; // The texture's size.
        // When another image may take the slot, in the counter the caller gives TakeOldestReusable: frames recorded so
        // far may sample it before.
        std::uint64_t reusableAt{};
        ImageFileStamp stamp; // The file's when it was read.
    };

    explicit ReleasedImageCache(ReleasedImageLimits limits = {});

    // Keeps the image as the newest. False when it is not kept: it can never fit (no images allowed, or it alone is
    // over the byte limit), or images over the limits were not taken out. After a Keep the caller takes what is now
    // over the limits (TakeEvicted) until that returns nothing.
    [[nodiscard]] bool Keep(Entry &&entry) noexcept;
    // The oldest image while the cache holds more than its limits; the newest one always stays.
    [[nodiscard]] std::optional<Entry> TakeEvicted() noexcept;
    // Takes out the image read for exactly this path and step.
    [[nodiscard]] std::optional<Entry> Take(std::wstring_view path, std::uint32_t step) noexcept;
    // Takes out an image of the path that serves the step (ImageStepCovers): the smallest read step, a read at the
    // file's size (step 0) last.
    [[nodiscard]] std::optional<Entry> TakeCovering(std::wstring_view path, std::uint32_t step) noexcept;
    // Whether TakeCovering would find one.
    [[nodiscard]] bool Covers(std::wstring_view path, std::uint32_t step) const noexcept;
    // Whether any step of the path is kept: only then is its file worth a look (TakeStale).
    [[nodiscard]] bool HoldsPath(std::wstring_view path) const noexcept;
    // Takes out one image of the path that its file outdated: its stamp differs from now, the file's stamp at this
    // moment (empty: the file is gone, so every one). Called until it returns nothing.
    [[nodiscard]] std::optional<Entry> TakeStale(std::wstring_view path,
                                                 const std::optional<ImageFileStamp> &now) noexcept;
    // Takes out the oldest image whose slot another image may take: its reusableAt is at most completed.
    [[nodiscard]] std::optional<Entry> TakeOldestReusable(std::uint64_t completed) noexcept;
    // Forgets every image, for a renderer whose textures are gone. Hits stay.
    void Clear() noexcept;

    [[nodiscard]] std::size_t Count() const noexcept { return kept_.size(); }
    [[nodiscard]] std::uint64_t Bytes() const noexcept { return bytes_; }
    // How many images Take and TakeCovering answered: reads that did not happen.
    [[nodiscard]] std::uint64_t Hits() const noexcept { return hits_; }

private:
    struct Kept final
    {
        Entry entry;
        // The path's hash, compared before the paths: many share a long folder.
        std::size_t pathHash{};
    };
    using Position = std::vector<Kept>::iterator;

    // Takes out the entry at the position; nothing for the end.
    [[nodiscard]] std::optional<Entry> TakeAt(Position position) noexcept;
    // The entry TakeCovering answers with, or the end.
    [[nodiscard]] std::vector<Kept>::const_iterator FindCovering(std::wstring_view path,
                                                                 std::uint32_t step) const noexcept;

    ReleasedImageLimits limits_;
    // Oldest first, with room for one more than the limit: Keep adds before the oldest leaves.
    std::vector<Kept> kept_;
    std::uint64_t bytes_{};
    std::uint64_t hits_{};
};

} // namespace PhantomCore

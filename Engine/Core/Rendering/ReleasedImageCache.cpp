#include "Rendering/ReleasedImageCache.h"

#include "Rendering/ImageFit.h"

#include <algorithm>
#include <functional>
#include <utility>

namespace PhantomCore
{
namespace
{
    [[nodiscard]] std::size_t HashOf(const std::wstring_view path) noexcept
    {
        return std::hash<std::wstring_view>{}(path);
    }

    // Whether a kept image is of the path whose hash is given with it.
    [[nodiscard]] auto IsOf(const std::wstring_view path) noexcept
    {
        return [path, hash = HashOf(path)](const auto &kept) noexcept
        { return kept.pathHash == hash && kept.entry.path == path; };
    }
} // namespace

ReleasedImageCache::ReleasedImageCache(const ReleasedImageLimits limits) : limits_(limits)
{
    if (limits_.images != 0)
        kept_.reserve(limits_.images + 1);
}

bool ReleasedImageCache::Keep(Entry &&entry) noexcept
{
    if (limits_.images == 0 || entry.bytes > limits_.bytes)
        return false;
    // Never grows the storage: a caller that left images over the limit gets no more kept.
    if (kept_.size() == kept_.capacity())
        return false;
    const std::size_t hash = HashOf(entry.path);
    bytes_ += entry.bytes;
    kept_.push_back({std::move(entry), hash});
    return true;
}

std::optional<ReleasedImageCache::Entry> ReleasedImageCache::TakeEvicted() noexcept
{
    if (kept_.size() <= limits_.images && bytes_ <= limits_.bytes)
        return std::nullopt;
    return TakeAt(kept_.begin());
}

std::optional<ReleasedImageCache::Entry> ReleasedImageCache::Take(const std::wstring_view path,
                                                                  const std::uint32_t step) noexcept
{
    const auto sameImage = [isOf = IsOf(path), step](const Kept &kept) noexcept
    { return kept.entry.step == step && isOf(kept); };
    std::optional<Entry> taken = TakeAt(std::ranges::find_if(kept_, sameImage));
    if (taken)
        ++hits_;
    return taken;
}

std::optional<ReleasedImageCache::Entry> ReleasedImageCache::TakeCovering(const std::wstring_view path,
                                                                          const std::uint32_t step) noexcept
{
    const auto found = FindCovering(path, step);
    std::optional<Entry> taken = TakeAt(kept_.begin() + (found - kept_.cbegin()));
    if (taken)
        ++hits_;
    return taken;
}

bool ReleasedImageCache::Covers(const std::wstring_view path, const std::uint32_t step) const noexcept
{
    return FindCovering(path, step) != kept_.cend();
}

bool ReleasedImageCache::HoldsPath(const std::wstring_view path) const noexcept
{
    return std::ranges::any_of(kept_, IsOf(path));
}

std::optional<ReleasedImageCache::Entry> ReleasedImageCache::TakeStale(
    const std::wstring_view path, const std::optional<ImageFileStamp> &now) noexcept
{
    const auto outdated = [isOf = IsOf(path), &now](const Kept &kept) noexcept
    { return isOf(kept) && now != kept.entry.stamp; };
    return TakeAt(std::ranges::find_if(kept_, outdated));
}

std::optional<ReleasedImageCache::Entry> ReleasedImageCache::TakeOldestReusable(const std::uint64_t completed) noexcept
{
    const auto reusable = [completed](const Kept &kept) noexcept { return kept.entry.reusableAt <= completed; };
    return TakeAt(std::ranges::find_if(kept_, reusable));
}

void ReleasedImageCache::Clear() noexcept
{
    kept_.clear();
    bytes_ = 0;
}

std::optional<ReleasedImageCache::Entry> ReleasedImageCache::TakeAt(const Position position) noexcept
{
    if (position == kept_.end())
        return std::nullopt;
    std::optional<Entry> taken{std::move(position->entry)};
    kept_.erase(position);
    bytes_ -= taken->bytes;
    return taken;
}

std::vector<ReleasedImageCache::Kept>::const_iterator ReleasedImageCache::FindCovering(
    const std::wstring_view path, const std::uint32_t step) const noexcept
{
    const auto isOf = IsOf(path);
    // Step 0 is the file's own size, the largest: it wraps to the last place.
    const auto size = [](const Kept &kept) noexcept { return kept.entry.step - 1; };
    auto best = kept_.cend();
    for (auto kept = kept_.cbegin(); kept != kept_.cend(); ++kept)
    {
        if (!ImageStepCovers(kept->entry.step, kept->entry.reduced, step) || !isOf(*kept))
            continue;
        if (best == kept_.cend() || size(*kept) < size(*best))
            best = kept;
    }
    return best;
}

} // namespace PhantomCore

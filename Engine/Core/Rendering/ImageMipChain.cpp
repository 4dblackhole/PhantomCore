#include "Rendering/ImageMipChain.h"

#include <algorithm>
#include <array>

namespace PhantomCore
{
namespace
{
    constexpr std::size_t Channels = 4;
    constexpr std::size_t AlphaChannel = 3;
    // An exact halving: two source pixels per side, four per destination pixel.
    constexpr std::uint32_t HalvingSide = 2;
    constexpr std::uint32_t HalvingPixels = HalvingSide * HalvingSide;
    // Added before dividing by HalvingPixels, so the quotient rounds to nearest, halves up.
    constexpr std::uint32_t HalvingRounding = HalvingPixels / 2;

    // The source pixels a destination pixel covers along one side (at most three: a side at least halves, so each
    // covers at most 2 + 1/n of them) and how much of each, in units where the whole destination pixel is the
    // source side's length: a destination pixel spans source / destination pixels, and measured in 1/destination
    // of a source pixel every boundary is an integer, so the shares are exact and sum to the source side.
    struct Taps final
    {
        std::array<std::uint32_t, 3> source{};
        std::array<std::uint32_t, 3> share{};
        std::size_t count{};
    };

    [[nodiscard]] std::vector<Taps> SideTaps(const std::uint32_t source, const std::uint32_t destination)
    {
        std::vector<Taps> sides(destination);
        for (std::uint32_t index = 0; index < destination; ++index)
        {
            const std::uint64_t begin = static_cast<std::uint64_t>(index) * source;
            const std::uint64_t end = begin + source;
            Taps &taps = sides[index];
            for (auto pixel = static_cast<std::uint32_t>(begin / destination); pixel < source; ++pixel)
            {
                const std::uint64_t pixelBegin = static_cast<std::uint64_t>(pixel) * destination;
                if (pixelBegin >= end || taps.count == taps.source.size())
                    break;
                const std::uint64_t covered =
                    std::min(end, pixelBegin + destination) - std::max(begin, pixelBegin);
                taps.source[taps.count] = pixel;
                taps.share[taps.count] = static_cast<std::uint32_t>(covered);
                ++taps.count;
            }
        }
        return sides;
    }

    // numerator / denominator rounded to the nearest integer, halves up.
    [[nodiscard]] std::byte RoundedQuotient(const std::uint64_t numerator, const std::uint64_t denominator) noexcept
    {
        return static_cast<std::byte>((numerator * 2 + denominator) / (denominator * 2));
    }

    // The same average for an exact halving (both sides even), in integers: four pixels of a quarter each. Rounds as
    // the general path does (to nearest, halves up), so both give the same bytes.
    void Halve(const std::span<const std::byte> source, const MipLevel &from, const std::span<std::byte> target,
               const MipLevel &to) noexcept
    {
        const std::size_t sourceRow = static_cast<std::size_t>(from.width) * Channels;
        for (std::uint32_t y = 0; y < to.height; ++y)
        {
            const std::byte *const top = source.data() + static_cast<std::size_t>(y) * HalvingSide * sourceRow;
            const std::byte *const bottom = top + sourceRow;
            std::byte *out = target.data() + static_cast<std::size_t>(y) * to.width * Channels;
            for (std::uint32_t x = 0; x < to.width; ++x, out += Channels)
            {
                const std::size_t left = static_cast<std::size_t>(x) * HalvingSide * Channels;
                const std::array<const std::byte *, HalvingPixels> pixels{top + left, top + left + Channels, bottom + left,
                                                                         bottom + left + Channels};
                std::array<std::uint32_t, Channels> weighted{};
                std::array<std::uint32_t, AlphaChannel> plain{};
                for (const std::byte *pixel : pixels)
                {
                    const auto alpha = std::to_integer<std::uint32_t>(pixel[AlphaChannel]);
                    for (std::size_t channel = 0; channel < AlphaChannel; ++channel)
                    {
                        const auto value = std::to_integer<std::uint32_t>(pixel[channel]);
                        weighted[channel] += value * alpha;
                        plain[channel] += value;
                    }
                    weighted[AlphaChannel] += alpha;
                }
                const std::uint32_t alpha = weighted[AlphaChannel];
                // A pixel with no alpha keeps the plain average of the colour under it (an alpha-bled edge stays its
                // colour when a smaller level filters it with its neighbours).
                for (std::size_t channel = 0; channel < AlphaChannel; ++channel)
                    out[channel] = static_cast<std::byte>(alpha > 0 ? (weighted[channel] * 2 + alpha) / (alpha * 2)
                                                                    : (plain[channel] + HalvingRounding) / HalvingPixels);
                out[AlphaChannel] = static_cast<std::byte>((alpha + HalvingRounding) / HalvingPixels);
            }
        }
    }

    void Downsample(const std::span<const std::byte> source, const MipLevel &from, const std::span<std::byte> target,
                    const MipLevel &to)
    {
        if (from.width == to.width * 2 && from.height == to.height * 2)
        {
            Halve(source, from, target, to);
            return;
        }
        const auto columns = SideTaps(from.width, to.width);
        const auto rows = SideTaps(from.height, to.height);
        // Shares are in units of 1/to.width and 1/to.height of a source pixel; one destination pixel is the whole.
        const std::uint64_t whole = static_cast<std::uint64_t>(from.width) * from.height;
        const std::size_t sourceRow = static_cast<std::size_t>(from.width) * Channels;
        std::byte *out = target.data();
        for (std::uint32_t y = 0; y < to.height; ++y)
        {
            const Taps &vertical = rows[y];
            for (std::uint32_t x = 0; x < to.width; ++x, out += Channels)
            {
                const Taps &horizontal = columns[x];
                // Colour weighted by alpha, so a transparent neighbour lends none; alpha by area. The plain colour
                // average is kept for a pixel with no alpha. Exact integers: at most 64 million source pixels of
                // 255 * 255 each.
                std::array<std::uint64_t, AlphaChannel> weighted{};
                std::array<std::uint64_t, AlphaChannel> plain{};
                std::uint64_t alpha = 0;
                for (std::size_t row = 0; row < vertical.count; ++row)
                {
                    const std::byte *const line = source.data() + vertical.source[row] * sourceRow;
                    for (std::size_t column = 0; column < horizontal.count; ++column)
                    {
                        const std::uint64_t share = static_cast<std::uint64_t>(vertical.share[row]) * horizontal.share[column];
                        const std::byte *const pixel = line + static_cast<std::size_t>(horizontal.source[column]) * Channels;
                        const std::uint64_t covered = share * std::to_integer<std::uint32_t>(pixel[AlphaChannel]);
                        for (std::size_t channel = 0; channel < AlphaChannel; ++channel)
                        {
                            const auto value = std::to_integer<std::uint32_t>(pixel[channel]);
                            weighted[channel] += covered * value;
                            plain[channel] += share * value;
                        }
                        alpha += covered;
                    }
                }
                for (std::size_t channel = 0; channel < AlphaChannel; ++channel)
                    out[channel] = alpha > 0 ? RoundedQuotient(weighted[channel], alpha) : RoundedQuotient(plain[channel], whole);
                out[AlphaChannel] = RoundedQuotient(alpha, whole);
            }
        }
    }
} // namespace

std::vector<MipLevel> MipLevelsOf(const std::uint32_t width, const std::uint32_t height)
{
    std::vector<MipLevel> levels;
    if (width == 0 || height == 0)
        return levels;
    MipLevel level{width, height, 0};
    while (true)
    {
        levels.push_back(level);
        if (level.width == 1 && level.height == 1)
            return levels;
        const std::size_t bytes = static_cast<std::size_t>(level.width) * level.height * Channels;
        level = {std::max(1U, level.width / 2), std::max(1U, level.height / 2), level.offset + bytes};
    }
}

std::size_t MipChainBytes(const std::span<const MipLevel> levels) noexcept
{
    if (levels.empty())
        return 0;
    const MipLevel &last = levels.back();
    return last.offset + static_cast<std::size_t>(last.width) * last.height * Channels;
}

bool FillMipChain(const std::span<std::byte> chain, const std::span<const MipLevel> levels)
{
    if (chain.size() < MipChainBytes(levels))
        return false;
    for (std::size_t index = 1; index < levels.size(); ++index)
    {
        const MipLevel &from = levels[index - 1];
        const MipLevel &to = levels[index];
        const std::size_t fromBytes = static_cast<std::size_t>(from.width) * from.height * Channels;
        const std::size_t toBytes = static_cast<std::size_t>(to.width) * to.height * Channels;
        Downsample(chain.subspan(from.offset, fromBytes), from, chain.subspan(to.offset, toBytes), to);
    }
    return true;
}

} // namespace PhantomCore

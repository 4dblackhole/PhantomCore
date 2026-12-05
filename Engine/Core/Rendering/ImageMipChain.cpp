#include "Rendering/ImageMipChain.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace PhantomCore
{
namespace
{
    constexpr std::size_t Channels = 4;
    constexpr std::size_t AlphaChannel = 3;
    constexpr double ChannelMaximum = 255.0;

    // One source pixel a destination pixel covers along one side, and the share of the destination it covers.
    struct Tap final
    {
        std::uint32_t source{};
        double weight{};
    };
    // At most three source pixels meet one destination pixel: a side halves, so each covers at most 2 + 1/n of them.
    struct Taps final
    {
        std::array<Tap, 3> taps{};
        std::size_t count{};
    };

    // For each destination pixel of a side, the source pixels under it and their shares (summing to 1).
    [[nodiscard]] std::vector<Taps> SideTaps(const std::uint32_t source, const std::uint32_t destination)
    {
        std::vector<Taps> sides(destination);
        const double scale = static_cast<double>(source) / destination;
        for (std::uint32_t index = 0; index < destination; ++index)
        {
            const double begin = index * scale, end = (index + 1) * scale;
            Taps &taps = sides[index];
            for (auto pixel = static_cast<std::uint32_t>(begin); pixel < source && pixel < end; ++pixel)
            {
                const double covered = std::min(end, pixel + 1.0) - std::max(begin, static_cast<double>(pixel));
                if (covered > 0 && taps.count < taps.taps.size())
                    taps.taps[taps.count++] = {pixel, covered / scale};
            }
        }
        return sides;
    }

    [[nodiscard]] std::byte Rounded(const double value) noexcept
    {
        return static_cast<std::byte>(std::clamp(std::lround(value), 0L, static_cast<long>(ChannelMaximum)));
    }

    // The same average for an exact halving (both sides even), in integers: four pixels of a quarter each. Rounds as
    // the general path does (to nearest, halves up), so both give the same bytes.
    void Halve(const std::span<const std::byte> source, const MipLevel &from, const std::span<std::byte> target,
               const MipLevel &to) noexcept
    {
        const std::size_t sourceRow = static_cast<std::size_t>(from.width) * Channels;
        for (std::uint32_t y = 0; y < to.height; ++y)
        {
            const std::byte *const top = source.data() + static_cast<std::size_t>(y) * 2 * sourceRow;
            const std::byte *const bottom = top + sourceRow;
            std::byte *out = target.data() + static_cast<std::size_t>(y) * to.width * Channels;
            for (std::uint32_t x = 0; x < to.width; ++x, out += Channels)
            {
                const std::array<const std::byte *, 4> pixels{top + x * 2 * Channels, top + (x * 2 + 1) * Channels,
                                                              bottom + x * 2 * Channels, bottom + (x * 2 + 1) * Channels};
                std::array<std::uint32_t, Channels> sum{};
                for (const std::byte *pixel : pixels)
                {
                    const auto alpha = std::to_integer<std::uint32_t>(pixel[AlphaChannel]);
                    for (std::size_t channel = 0; channel < AlphaChannel; ++channel)
                        sum[channel] += std::to_integer<std::uint32_t>(pixel[channel]) * alpha;
                    sum[AlphaChannel] += alpha;
                }
                const std::uint32_t alpha = sum[AlphaChannel];
                for (std::size_t channel = 0; channel < AlphaChannel; ++channel)
                    out[channel] = alpha > 0 ? static_cast<std::byte>((sum[channel] * 2 + alpha) / (alpha * 2)) : std::byte{};
                out[AlphaChannel] = static_cast<std::byte>((alpha + 2) / 4);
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
        for (std::uint32_t y = 0; y < to.height; ++y)
        {
            for (std::uint32_t x = 0; x < to.width; ++x)
            {
                // Colour weighted by alpha, so a transparent neighbour lends none; alpha by area.
                std::array<double, Channels> sum{};
                for (std::size_t row = 0; row < rows[y].count; ++row)
                {
                    const Tap &vertical = rows[y].taps[row];
                    for (std::size_t column = 0; column < columns[x].count; ++column)
                    {
                        const Tap &horizontal = columns[x].taps[column];
                        const double weight = vertical.weight * horizontal.weight;
                        const std::size_t at =
                            (static_cast<std::size_t>(vertical.source) * from.width + horizontal.source) * Channels;
                        const double alpha = std::to_integer<int>(source[at + AlphaChannel]) * weight;
                        for (std::size_t channel = 0; channel < AlphaChannel; ++channel)
                            sum[channel] += std::to_integer<int>(source[at + channel]) * alpha;
                        sum[AlphaChannel] += alpha;
                    }
                }
                std::byte *const out = target.data() + (static_cast<std::size_t>(y) * to.width + x) * Channels;
                const double alpha = sum[AlphaChannel];
                for (std::size_t channel = 0; channel < AlphaChannel; ++channel)
                    out[channel] = alpha > 0 ? Rounded(sum[channel] / alpha) : std::byte{};
                out[AlphaChannel] = Rounded(alpha);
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

void FillMipChain(const std::span<std::byte> chain, const std::span<const MipLevel> levels)
{
    if (chain.size() < MipChainBytes(levels))
        return;
    for (std::size_t index = 1; index < levels.size(); ++index)
    {
        const MipLevel &from = levels[index - 1], &to = levels[index];
        const std::size_t fromBytes = static_cast<std::size_t>(from.width) * from.height * Channels;
        const std::size_t toBytes = static_cast<std::size_t>(to.width) * to.height * Channels;
        Downsample(chain.subspan(from.offset, fromBytes), from, chain.subspan(to.offset, toBytes), to);
    }
}

} // namespace PhantomCore

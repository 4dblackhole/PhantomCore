#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace PhantomCore::VideoDetail
{
// The RGBA pixels of a picture whose rows start rowBytes bytes apart. The last row may end with its pixels.
struct RgbaView
{
    std::span<const std::uint8_t> pixels;
    std::uint32_t rowBytes{};
};

// Bytes of an NV12 picture of an even size.
[[nodiscard]] constexpr std::size_t Nv12Bytes(const std::uint32_t width, const std::uint32_t height) noexcept
{
    return static_cast<std::size_t>(width) * height * 3 / 2;
}

// Whether a picture of this height is written in the colours of HD video (BT.709) or of SD (BT.601). The H.264 encoder
// of Windows does not write which one a file has, so players go by this customary line.
[[nodiscard]] constexpr bool UsesHdColors(const std::uint32_t height) noexcept
{
    return height >= 720;
}

// The top-left width x height pixels (both even) as NV12 in video range (16..235) and the colours UsesHdColors tells:
// the luma rows, then rows of U and V pairs, each the average of four pixels.
void ConvertToNv12(const RgbaView& source, std::uint32_t width, std::uint32_t height, std::span<std::uint8_t> target);
} // namespace PhantomCore::VideoDetail

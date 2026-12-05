#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The smaller levels a decoded image file keeps beside its own pixels, so a texture drawn smaller than the file samples a
// level near its drawn size (the Visual2D and mesh samplers are trilinear). Pixels are tightly packed RGBA8 rows, top row
// first, with straight (not premultiplied) alpha; the levels follow one another in one buffer, the image itself first.
namespace PhantomCore
{
// One level: its size and where its rows start in the chain's buffer, in bytes.
struct MipLevel final
{
    std::uint32_t width{};
    std::uint32_t height{};
    std::size_t offset{};
};

// The levels of a width x height image: each half the one before (floor, at least 1) down to 1x1, level 0 first.
// Empty for an empty size.
[[nodiscard]] std::vector<MipLevel> MipLevelsOf(std::uint32_t width, std::uint32_t height);
// The bytes the whole chain takes: the last level's end.
[[nodiscard]] std::size_t MipChainBytes(std::span<const MipLevel> levels) noexcept;
// Fills levels 1.. of chain from its level 0 (already in chain at offset 0). Each level is the area average of the one
// before it, over the source area each of its pixels covers (an odd side gives three weighted pixels). Colour is
// averaged weighted by alpha and stored straight again, so transparent pixels lend no colour to an edge; a pixel with
// no alpha keeps the plain average of the colour under it (the colour an alpha-bled edge was given). Values round to
// the nearest integer. False, with nothing written, when chain holds fewer than MipChainBytes(levels) bytes.
[[nodiscard]] bool FillMipChain(std::span<std::byte> chain, std::span<const MipLevel> levels);

} // namespace PhantomCore

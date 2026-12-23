#pragma once

#include "Rendering/ImageFileStamp.h"
#include "Rendering/ImageMipChain.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// Reading an image file into the pixels a texture uploads. It needs no device, so it runs on the preparation worker
// and in CPU tests; the calling thread must have COM initialized.
namespace PhantomCore::D3D12Detail
{
// An image file's straight-alpha RGBA8 pixels and its smaller levels (ImageMipChain), in one buffer, level 0 first.
struct DecodedImage final
{
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<MipLevel> levels;
    std::vector<std::byte> pixels;
    // Read smaller than at the file's own size, for its step (TextureInfo::reduced).
    bool reduced{};
    // The file's just before it was opened: a file changed while it is read has another stamp afterwards, so the
    // pixels are never taken for the newer version.
    std::optional<ImageFileStamp> stamp;
};
// The pixels of an image file, or why the file could not be read or decoded.
using DecodeResult = std::variant<DecodedImage, std::string>;

// What an image file's first frame says about itself, read without decoding a pixel.
struct ImageFileHeader final
{
    std::uint32_t width{};
    std::uint32_t height{};
    // The file's as the header was read (see DecodedImage::stamp).
    std::optional<ImageFileStamp> stamp;
};
// The header of path, or why the file could not be opened: the reason DecodeImageFile gives for the same file. A file
// whose header reads may still fail to decode. Only a failing WIC factory throws.
[[nodiscard]] std::variant<ImageFileHeader, std::string> ReadImageFileHeader(const std::filesystem::path& path);

// The size DecodeImageFile gives a fileWidth x fileHeight file at a size step, and whether that is smaller than the
// file's own size read (DecodedImage::reduced).
struct DecodedExtent final
{
    std::uint32_t width{};
    std::uint32_t height{};
    bool reduced{};
};
[[nodiscard]] DecodedExtent DecodedExtentOf(std::uint32_t fileWidth, std::uint32_t fileHeight,
                                            std::uint32_t step) noexcept;

// Decodes path at a size step (ImageFitStep; 0 keeps its size), scaled down further when it exceeds a D3D12 texture
// side or the pixel budget. A file that is missing or does not decode is a result; only a failing WIC factory throws.
[[nodiscard]] DecodeResult DecodeImageFile(const std::filesystem::path& path, std::uint32_t step);
} // namespace PhantomCore::D3D12Detail

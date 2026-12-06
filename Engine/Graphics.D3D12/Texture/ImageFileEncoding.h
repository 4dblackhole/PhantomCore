#pragma once

#include "Rendering/ImageFile.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>

// Writing RGBA8 rows as a PNG file (SaveImageFile, the frame image file writer). It needs no device, so it runs on
// the writer thread and in CPU tests; the calling thread must have COM initialized.
namespace PhantomCore::D3D12Detail
{
// Rows of RGBA8 pixels, top row first, rowPitch bytes apart (at least width * 4). Borrowed for the write.
struct RgbaRows final
{
    const std::byte* data{}; // style-allow(raw-pointer-member): borrowed for one write, like a span.
    std::uint32_t width{};
    std::uint32_t height{};
    std::size_t rowPitch{};
};

// Writes rows as a 24-bit PNG at path (alpha dropped): parent folders are made, the file is written under a
// temporary name beside it and renamed without replacing an existing file. Every failure is a result, and the
// temporary file is removed on failure.
[[nodiscard]] ImageFileResult WritePngFile(const RgbaRows& rows, const std::filesystem::path& path);
}// namespace PhantomCore::D3D12Detail

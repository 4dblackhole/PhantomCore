#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>

// Test image files written byte for byte, so a test knows every pixel a decoder reads.
namespace TestPng
{
using Rgba = std::array<std::uint8_t, 4>;

// An RGBA8 PNG of pixel(x, y), stored without compression (zlib stored blocks), so it keeps exact alpha.
void Write(const std::filesystem::path &path, std::uint32_t width, std::uint32_t height,
           const std::function<Rgba(std::uint32_t, std::uint32_t)> &pixel);
} // namespace TestPng

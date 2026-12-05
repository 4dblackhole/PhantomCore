#include "TestPng.h"

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <vector>

namespace TestPng
{
namespace
{
    std::uint32_t Crc(const std::vector<std::uint8_t> &bytes, const std::size_t begin)
    {
        std::uint32_t crc = 0xFFFFFFFFU;
        for (std::size_t index = begin; index < bytes.size(); ++index)
        {
            crc ^= bytes[index];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
        return ~crc;
    }

    void PutBig32(std::vector<std::uint8_t> &bytes, const std::uint32_t value)
    {
        for (int shift = 24; shift >= 0; shift -= 8)
            bytes.push_back(static_cast<std::uint8_t>(value >> shift));
    }

    void Chunk(std::vector<std::uint8_t> &file, const char *type, const std::vector<std::uint8_t> &data)
    {
        PutBig32(file, static_cast<std::uint32_t>(data.size()));
        const std::size_t start = file.size();
        file.insert(file.end(), type, type + 4);
        file.insert(file.end(), data.begin(), data.end());
        PutBig32(file, Crc(file, start));
    }
} // namespace


void Write(const std::filesystem::path &path, const std::uint32_t width, const std::uint32_t height,
       const std::function<Rgba(std::uint32_t, std::uint32_t)> &pixel)
{
    std::vector<std::uint8_t> raw;
    for (std::uint32_t y = 0; y < height; ++y)
    {
        raw.push_back(0);
        for (std::uint32_t x = 0; x < width; ++x)
        {
            const Rgba value = pixel(x, y);
            raw.insert(raw.end(), value.begin(), value.end());
        }
    }
    std::vector<std::uint8_t> zlib{0x78, 0x01};
    constexpr std::size_t BlockLimit = 65535;
    for (std::size_t at = 0; at < raw.size(); at += BlockLimit)
    {
        const auto length = static_cast<std::uint16_t>(std::min(BlockLimit, raw.size() - at));
        zlib.push_back(at + length >= raw.size() ? 1 : 0);
        zlib.push_back(static_cast<std::uint8_t>(length));
        zlib.push_back(static_cast<std::uint8_t>(length >> 8));
        zlib.push_back(static_cast<std::uint8_t>(~length));
        zlib.push_back(static_cast<std::uint8_t>(~length >> 8));
        zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(at),
                    raw.begin() + static_cast<std::ptrdiff_t>(at + length));
    }
    std::uint32_t a = 1, b = 0;
    for (const std::uint8_t byte : raw)
    {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    PutBig32(zlib, (b << 16) | a);
    std::vector<std::uint8_t> header;
    PutBig32(header, width);
    PutBig32(header, height);
    header.insert(header.end(), {8, 6, 0, 0, 0});
    std::vector<std::uint8_t> file{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    Chunk(file, "IHDR", header);
    Chunk(file, "IDAT", zlib);
    Chunk(file, "IEND", {});
    std::ofstream out(path, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.write(reinterpret_cast<const char *>(file.data()), static_cast<std::streamsize>(file.size()));
}

} // namespace TestPng

#include "ImageFileDecodingTests.h"
#include "TestPng.h"
#include "Texture/ImageFileDecoding.h"

#include <Windows.h>
#include <objbase.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <variant>

using namespace PhantomCore;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view message)
    {
        if (condition)
            return;
        ++failureCount;
        std::cerr << "Image file decoding test: " << message << '\n';
    }

    // A faint glow: colour (200, 100, 50) at alpha 8, and the furthest a reduced read may move each colour channel.
    constexpr TestPng::Rgba Faint{200, 100, 50, 8};
    constexpr int FaintTolerance = 2;
    // A 512x512 file red left of column 260 and transparent right of it, read at step 64: texel 32 mixes four red
    // and four transparent pixels.
    constexpr std::uint32_t EdgeSide = 512;
    constexpr std::uint32_t EdgeRed = 260;
    constexpr std::uint32_t EdgeStep = 64;
    constexpr std::uint32_t EdgeMixed = EdgeRed / (EdgeSide / EdgeStep);

    struct Pixel
    {
        int red{};
        int green{};
        int blue{};
        int alpha{};
    };

    Pixel At(const D3D12Detail::DecodedImage &image, const std::uint32_t x, const std::uint32_t y)
    {
        const std::size_t at = (static_cast<std::size_t>(y) * image.width + x) * 4;
        const auto channel = [&](const std::size_t offset) { return std::to_integer<int>(image.pixels.at(at + offset)); };
        return {channel(0), channel(1), channel(2), channel(3)};
    }

    const D3D12Detail::DecodedImage *Decoded(const D3D12Detail::DecodeResult &result, const std::string_view what)
    {
        const auto *const image = std::get_if<D3D12Detail::DecodedImage>(&result);
        Check(image != nullptr, std::string(what) + " does not decode.");
        return image;
    }

    // What the file's header promises for a step is what decoding it gives: size, reduced flag and level count.
    void CheckHeaderPromise(const std::filesystem::path &path, const std::uint32_t step,
                            const D3D12Detail::DecodedImage &image, const std::string_view what)
    {
        const auto header = D3D12Detail::ReadImageFileHeader(path);
        const auto *const read = std::get_if<D3D12Detail::ImageFileHeader>(&header);
        if (read == nullptr)
        {
            Check(false, std::string(what) + " has no header.");
            return;
        }
        const D3D12Detail::DecodedExtent promised = D3D12Detail::DecodedExtentOf(read->width, read->height, step);
        Check(promised.width == image.width && promised.height == image.height && promised.reduced == image.reduced,
              std::string(what) + " is promised another size than it decodes to.");
        Check(MipLevelsOf(promised.width, promised.height).size() == image.levels.size(),
              std::string(what) + " is promised another level count than it decodes to.");
    }

    void TestReducedFlag(const std::filesystem::path &directory)
    {
        const auto square = directory / "square-512.png";
        TestPng::Write(square, 512, 512, [](std::uint32_t, std::uint32_t) { return TestPng::Rgba{10, 20, 30, 255}; });
        const auto wide = directory / "wide-1024x512.png";
        TestPng::Write(wide, 1024, 512, [](std::uint32_t, std::uint32_t) { return TestPng::Rgba{10, 20, 30, 255}; });
        const struct
        {
            std::filesystem::path path;
            std::uint32_t step;
            std::uint32_t width, height;
            bool reduced;
            std::string_view what;
        } cases[] = {
            {square, 0, 512, 512, false, "512x512 at its own size"},
            {square, 512, 512, 512, false, "512x512 at step 512 (short side equals the step)"},
            {square, 1024, 512, 512, false, "512x512 at step 1024"},
            {square, 256, 256, 256, true, "512x512 at step 256"},
            {wide, 512, 1024, 512, false, "1024x512 at step 512"},
            {wide, 128, 256, 128, true, "1024x512 at step 128"},
        };
        for (const auto &expected : cases)
        {
            const auto result = D3D12Detail::DecodeImageFile(expected.path, expected.step);
            if (const auto *const image = Decoded(result, expected.what))
            {
                Check(image->width == expected.width && image->height == expected.height,
                      std::string(expected.what) + " has the wrong size.");
                Check(image->reduced == expected.reduced, std::string(expected.what) + " has the wrong reduced flag.");
                CheckHeaderPromise(expected.path, expected.step, *image, expected.what);
            }
        }
    }

    // The header read without decoding and the size a step will give: what a texture is promised to be before its
    // file is decoded. A missing or broken file gives the reason its decoding gives.
    void TestHeader(const std::filesystem::path &directory)
    {
        const auto path = directory / "header-300x200.png";
        TestPng::Write(path, 300, 200, [](std::uint32_t, std::uint32_t) { return TestPng::Rgba{10, 20, 30, 255}; });
        const auto header = D3D12Detail::ReadImageFileHeader(path);
        const auto *const read = std::get_if<D3D12Detail::ImageFileHeader>(&header);
        Check(read != nullptr && read->width == 300 && read->height == 200, "A header gives the file's size.");
        Check(read != nullptr && read->stamp && read->stamp == ReadImageFileStamp(path), "A header carries the file's stamp.");
        for (const std::uint32_t step : {0U, 64U, 128U, 256U, 1024U})
        {
            const auto result = D3D12Detail::DecodeImageFile(path, step);
            if (const auto *const image = Decoded(result, "The 300x200 file"))
                CheckHeaderPromise(path, step, *image, "300x200 at step " + std::to_string(step));
        }
        const auto broken = directory / "broken.png";
        std::ofstream(broken, std::ios::binary) << "no image";
        for (const auto &bad : {directory / "missing-header.png", broken})
        {
            const auto failed = D3D12Detail::ReadImageFileHeader(bad);
            const auto decoded = D3D12Detail::DecodeImageFile(bad, 0);
            Check(std::holds_alternative<std::string>(failed) && std::holds_alternative<std::string>(decoded),
                  "A file that cannot be opened has no header and no pixels.");
            if (std::holds_alternative<std::string>(failed) && std::holds_alternative<std::string>(decoded))
                Check(std::get<std::string>(failed) == std::get<std::string>(decoded),
                      "A header that does not read gives the reason decoding gives.");
        }
    }

    void TestFaintHue(const std::filesystem::path &directory)
    {
        const auto path = directory / "faint.png";
        TestPng::Write(path, 256, 256, [](std::uint32_t, std::uint32_t) { return Faint; });
        const auto result = D3D12Detail::DecodeImageFile(path, 64);
        const auto *const image = Decoded(result, "The faint file");
        if (image == nullptr)
            return;
        const Pixel pixel = At(*image, 31, 31);
        const auto within = [](const int value, const int expected) { return std::abs(value - expected) <= FaintTolerance; };
        Check(within(pixel.red, Faint[0]) && within(pixel.green, Faint[1]) && within(pixel.blue, Faint[2]),
              "A faint pixel read at a quarter loses its hue: " + std::to_string(pixel.red) + "," +
                  std::to_string(pixel.green) + "," + std::to_string(pixel.blue));
        Check(pixel.alpha == Faint[3], "A faint pixel read at a quarter changes its alpha.");
    }

    void TestEdge(const std::filesystem::path &directory)
    {
        const auto path = directory / "edge.png";
        TestPng::Write(path, EdgeSide, EdgeSide, [](const std::uint32_t x, std::uint32_t) {
            return x < EdgeRed ? TestPng::Rgba{255, 0, 0, 255} : TestPng::Rgba{0, 0, 0, 0};
        });
        const auto result = D3D12Detail::DecodeImageFile(path, EdgeStep);
        const auto *const image = Decoded(result, "The edge file");
        if (image == nullptr)
            return;
        const Pixel mixed = At(*image, EdgeMixed, 10);
        Check(mixed.alpha > 64 && mixed.alpha < 192, "The edge texel mixes red and transparent pixels.");
        Check(mixed.red >= 255 - FaintTolerance && mixed.green <= FaintTolerance,
              "The edge texel is darker than red (a dark rim): red " + std::to_string(mixed.red));
    }

    // The pixels carry the stamp of the file they were read from, at every step; a file changed afterwards has another.
    void TestStamp(const std::filesystem::path &directory)
    {
        const auto path = directory / "stamped.png";
        const auto solid = [&path](const std::uint32_t side) {
            TestPng::Write(path, side, side,
                           [](std::uint32_t, std::uint32_t) { return TestPng::Rgba{10, 20, 30, 255}; });
        };
        solid(128);
        const auto written = ReadImageFileStamp(path);
        for (const std::uint32_t step : {0U, 64U})
        {
            const auto result = D3D12Detail::DecodeImageFile(path, step);
            if (const auto *const image = Decoded(result, "The stamped file"))
                Check(written && image->stamp == written, "The pixels must carry the file's stamp.");
        }
        const auto before = D3D12Detail::DecodeImageFile(path, 0);
        solid(256);
        const auto *const old = Decoded(before, "The file before it changed");
        Check(old != nullptr && old->stamp != ReadImageFileStamp(path),
              "A changed file must outdate the pixels read before.");
    }

    void TestMissing(const std::filesystem::path &directory)
    {
        const auto result = D3D12Detail::DecodeImageFile(directory / "missing.png", 64);
        Check(std::holds_alternative<std::string>(result), "A missing file is a reason, not pixels.");
    }
} // namespace

int TestImageFileDecoding()
{
    failureCount = 0;
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory =
        std::filesystem::temp_directory_path() / ("phantomcore-image-decoding-" + std::to_string(nonce));
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    try
    {
        std::filesystem::create_directories(directory);
        TestReducedFlag(directory);
        TestHeader(directory);
        TestFaintHue(directory);
        TestEdge(directory);
        TestStamp(directory);
        TestMissing(directory);
    }
    catch (const std::exception &error)
    {
        Check(false, error.what());
    }
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    if (SUCCEEDED(apartment))
        CoUninitialize();
    std::cout << (failureCount == 0 ? "Image file decoding tests passed.\n" : "Image file decoding tests failed.\n");
    return failureCount;
}

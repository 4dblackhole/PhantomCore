#include "ImageMipChainTests.h"
#include "PhantomCore.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    using Rgba = std::array<int, 4>;

    // A chain whose level 0 is pixels (row by row), with its smaller levels filled.
    std::pair<std::vector<MipLevel>, std::vector<std::byte>> Chain(const std::uint32_t width, const std::uint32_t height,
                                                                    const std::vector<Rgba> &pixels)
    {
        auto levels = MipLevelsOf(width, height);
        std::vector<std::byte> bytes(MipChainBytes(levels));
        for (std::size_t index = 0; index < pixels.size(); ++index)
            for (std::size_t channel = 0; channel < 4; ++channel)
                bytes[index * 4 + channel] = static_cast<std::byte>(pixels[index][channel]);
        Check(FillMipChain(bytes, levels), "A buffer of MipChainBytes fills.");
        return {std::move(levels), std::move(bytes)};
    }

    Rgba PixelOf(const std::vector<MipLevel> &levels, const std::vector<std::byte> &bytes, const std::size_t level,
                 const std::uint32_t x, const std::uint32_t y)
    {
        const std::size_t at = levels[level].offset + (static_cast<std::size_t>(y) * levels[level].width + x) * 4;
        return {std::to_integer<int>(bytes[at]), std::to_integer<int>(bytes[at + 1]), std::to_integer<int>(bytes[at + 2]),
                std::to_integer<int>(bytes[at + 3])};
    }

    void TestSizes()
    {
        Check(MipLevelsOf(0, 4).empty() && MipLevelsOf(4, 0).empty(), "An empty size has no levels.");
        Check(MipLevelsOf(1, 1).size() == 1, "1x1 is its own only level.");
        Check(MipLevelsOf(2, 2).size() == 2 && MipLevelsOf(2, 2)[1].width == 1, "2x2 halves once to 1x1.");
        const auto odd = MipLevelsOf(5, 3);
        Check(odd.size() == 3 && odd[1].width == 2 && odd[1].height == 1 && odd[2].width == 1,
              "5x3 halves to 2x1 then 1x1 (floor, at least 1).");
        const auto square = MipLevelsOf(256, 256);
        Check(square.size() == 9 && square.back().width == 1 && square.back().height == 1, "256x256 has 9 levels.");
        const auto thin = MipLevelsOf(1000, 7);
        Check(thin.size() == 10 && thin[1].width == 500 && thin[1].height == 3 && thin[3].height == 1,
              "1000x7 keeps halving its width after its height reaches 1.");
        // The levels follow one another; the whole chain is at most a third more than the image.
        Check(square[1].offset == 256 * 256 * 4 && square[2].offset == square[1].offset + 128 * 128 * 4,
              "Each level starts where the one before ends.");
        const std::size_t base = 256 * 256 * 4;
        Check(MipChainBytes(square) <= base * 4 / 3 + 4, "A chain takes at most 4/3 of its image.");
    }

    void TestValues()
    {
        // One colour stays that colour at every level.
        std::vector<Rgba> solid(5 * 3, Rgba{10, 200, 30, 180});
        const auto [solidLevels, solidBytes] = Chain(5, 3, solid);
        bool same = true;
        for (std::size_t level = 0; level < solidLevels.size(); ++level)
            same = same && PixelOf(solidLevels, solidBytes, level, 0, 0) == Rgba{10, 200, 30, 180};
        Check(same, "A one-colour image keeps its colour at every level.");
        // 2x2 checkerboard of white and black: grey, rounded to the nearest (127.5 -> 128).
        const auto [checkerLevels, checkerBytes] =
            Chain(2, 2, {{255, 255, 255, 255}, {0, 0, 0, 255}, {0, 0, 0, 255}, {255, 255, 255, 255}});
        Check(PixelOf(checkerLevels, checkerBytes, 1, 0, 0) == Rgba{128, 128, 128, 255},
              "A checkerboard averages to grey.");
        // An odd side: 5 -> 2, the first pixel covers 2.5 source pixels (shares .4, .4, .2).
        const auto [oddLevels, oddBytes] =
            Chain(5, 1, {{0, 0, 0, 255}, {100, 100, 100, 255}, {200, 200, 200, 255}, {50, 50, 50, 255}, {250, 250, 250, 255}});
        Check(PixelOf(oddLevels, oddBytes, 1, 0, 0) == Rgba{80, 80, 80, 255},
              "An odd side weights its pixels by the area each pixel covers.");
        Check(PixelOf(oddLevels, oddBytes, 1, 1, 0) == Rgba{160, 160, 160, 255},
              "The second pixel of an odd side covers the rest.");
    }

    void TestAlpha()
    {
        // Opaque red beside transparent black: the edge keeps red; only its alpha falls.
        const auto [edgeLevels, edgeBytes] = Chain(2, 1, {{255, 0, 0, 255}, {0, 0, 0, 0}});
        Check(PixelOf(edgeLevels, edgeBytes, 1, 0, 0) == Rgba{255, 0, 0, 128},
              "Transparent pixels lend no colour to an edge.");
        // 4x4: the left half opaque red, the right half transparent black; every level stays red.
        std::vector<Rgba> half;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                half.push_back(x < 2 ? Rgba{255, 0, 0, 255} : Rgba{0, 0, 0, 0});
        const auto [halfLevels, halfBytes] = Chain(4, 4, half);
        Check(PixelOf(halfLevels, halfBytes, 1, 0, 0) == Rgba{255, 0, 0, 255} &&
                  PixelOf(halfLevels, halfBytes, 1, 1, 0) == Rgba{0, 0, 0, 0},
              "Level 1 keeps the opaque half and the transparent half apart.");
        Check(PixelOf(halfLevels, halfBytes, 2, 0, 0) == Rgba{255, 0, 0, 128}, "Level 2 is red at half alpha.");
        // A colour under a low alpha still averages by its alpha.
        const auto [mixLevels, mixBytes] = Chain(2, 1, {{0, 0, 255, 64}, {255, 0, 0, 192}});
        Check(PixelOf(mixLevels, mixBytes, 1, 0, 0) == Rgba{191, 0, 64, 128}, "Colours mix in proportion to alpha.");
        // A wholly transparent image keeps its colour at every level (an alpha-bled edge is not darkened when a
        // smaller level filters it with its neighbours), through the halving and the odd-side path alike.
        const auto [clearLevels, clearBytes] = Chain(4, 2, std::vector<Rgba>(8, Rgba{90, 40, 20, 0}));
        Check(PixelOf(clearLevels, clearBytes, 1, 0, 0) == Rgba{90, 40, 20, 0} &&
                  PixelOf(clearLevels, clearBytes, 2, 0, 0) == Rgba{90, 40, 20, 0},
              "A transparent image keeps its colour at every smaller level.");
        const auto [whiteLevels, whiteBytes] = Chain(2, 2, std::vector<Rgba>(4, Rgba{255, 255, 255, 0}));
        Check(PixelOf(whiteLevels, whiteBytes, 1, 0, 0) == Rgba{255, 255, 255, 0},
              "A 2x2 block of transparent white stays transparent white.");
        const auto [oddLevels, oddBytes] = Chain(3, 1, {{255, 255, 255, 0}, {255, 255, 255, 0}, {0, 0, 0, 0}});
        Check(PixelOf(oddLevels, oddBytes, 1, 0, 0) == Rgba{170, 170, 170, 0},
              "Transparent pixels of an odd side average their colour by area.");
        const auto [blackLevels, blackBytes] = Chain(2, 2, std::vector<Rgba>(4, Rgba{0, 0, 0, 0}));
        Check(PixelOf(blackLevels, blackBytes, 1, 0, 0) == Rgba{0, 0, 0, 0}, "Transparent black stays black.");
        // A pixel with any alpha still takes only the colour of the pixels that have it.
        const auto [bledLevels, bledBytes] = Chain(2, 1, {{255, 0, 0, 255}, {0, 255, 0, 0}});
        Check(PixelOf(bledLevels, bledBytes, 1, 0, 0) == Rgba{255, 0, 0, 128},
              "A transparent pixel's colour does not mix into an opaque one.");
    }

    void TestUndersizedBuffer()
    {
        const auto levels = MipLevelsOf(4, 4);
        std::vector<std::byte> bytes(MipChainBytes(levels) - 1, std::byte{7});
        Check(!FillMipChain(bytes, levels), "A buffer smaller than MipChainBytes is reported.");
        Check(bytes.back() == std::byte{7}, "A buffer that is too small is left as it was.");
    }
    // An exact halving (both sides even) takes an integer path; it gives the bytes the area average gives.
    void TestHalvingMatchesAverage()
    {
        constexpr std::uint32_t Width = 16, Height = 10;
        std::vector<Rgba> pixels;
        std::uint32_t seed = 12345;
        const auto next = [&seed] {
            seed = seed * 1664525U + 1013904223U;
            return static_cast<int>(seed >> 24);
        };
        for (std::uint32_t index = 0; index < Width * Height; ++index)
            pixels.push_back({next(), next(), next(), index % 5 == 0 ? 0 : next()});
        const auto [levels, bytes] = Chain(Width, Height, pixels);
        bool same = true;
        for (std::uint32_t y = 0; y < Height / 2; ++y)
            for (std::uint32_t x = 0; x < Width / 2; ++x)
            {
                double alpha = 0;
                std::array<double, 3> colour{};
                std::array<double, 3> plain{};
                for (const auto &[dx, dy] : {std::pair{0U, 0U}, std::pair{1U, 0U}, std::pair{0U, 1U}, std::pair{1U, 1U}})
                {
                    const Rgba &pixel = pixels[(y * 2 + dy) * Width + x * 2 + dx];
                    alpha += pixel[3] * .25;
                    for (std::size_t channel = 0; channel < 3; ++channel)
                    {
                        colour[channel] += pixel[channel] * pixel[3] * .25;
                        plain[channel] += pixel[channel] * .25;
                    }
                }
                Rgba expected{0, 0, 0, static_cast<int>(std::lround(alpha))};
                for (std::size_t channel = 0; channel < 3; ++channel)
                    expected[channel] = static_cast<int>(std::lround(alpha > 0 ? colour[channel] / alpha : plain[channel]));
                same = same && PixelOf(levels, bytes, 1, x, y) == expected;
            }
        Check(same, "The integer halving gives the area average's bytes.");
    }
    // How long a chain takes to build at common and odd sizes (printed, not checked: it depends on the machine).
    void ReportChainTimes()
    {
        const auto time = [](const std::uint32_t width, const std::uint32_t height) {
            const auto levels = MipLevelsOf(width, height);
            std::vector<std::byte> bytes(MipChainBytes(levels), std::byte{200});
            const auto from = std::chrono::steady_clock::now();
            Check(FillMipChain(bytes, levels), "A timed chain fills.");
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        };
        // Odd sides take the general (weighted) path at every level.
        std::cout << "Mip chain build: 1920x1080 " << time(1920, 1080) << " ms, 4096x4096 " << time(4096, 4096)
                  << " ms, 1919x1079 " << time(1919, 1079) << " ms, 4095x4095 " << time(4095, 4095) << " ms." << std::endl;
    }
} // namespace

int TestImageMipChain()
{
    failureCount = 0;
    TestSizes();
    TestValues();
    TestAlpha();
    TestUndersizedBuffer();
    TestHalvingMatchesAverage();
    ReportChainTimes();
    std::cout << (failureCount == 0 ? "Image mip chain tests passed.\n" : "Image mip chain tests failed.\n");
    return failureCount;
}

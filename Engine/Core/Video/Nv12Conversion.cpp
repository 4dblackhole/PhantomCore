#include "Video/Nv12Conversion.h"

#include "Contract/ContractFailure.h"

#include <cstddef>

namespace PhantomCore::VideoDetail
{
namespace
{
    // 16-bit fixed point: luma spans 219 steps from 16, chroma 224 around 128.
    constexpr int Shift = 16;
    constexpr double One = 1 << Shift;
    constexpr double LumaRange = 219.0 / 255.0, ChromaRange = 224.0 / 255.0;
    [[nodiscard]] constexpr int Fixed(const double value) noexcept
    {
        return static_cast<int>(value * One + (value < 0 ? -0.5 : 0.5));
    }
    // What each colour channel adds to luma, to U (blue) and to V (red).
    struct Matrix
    {
        int lumaRed, lumaGreen, lumaBlue;
        int blueRed, blueGreen, blueBlue;
        int redRed, redGreen, redBlue;
    };
    // The matrix of a standard from its luma weights of red and blue.
    [[nodiscard]] constexpr Matrix MatrixOf(const double red, const double blue) noexcept
    {
        const double green = 1.0 - red - blue;
        const double blueScale = ChromaRange / (2.0 * (1.0 - blue)), redScale = ChromaRange / (2.0 * (1.0 - red));
        // Each chroma row adds up to nothing, so grey stays grey.
        const int blueRed = Fixed(-red * blueScale), blueGreen = Fixed(-green * blueScale);
        const int redGreen = Fixed(-green * redScale), redBlue = Fixed(-blue * redScale);
        return {Fixed(red * LumaRange), Fixed(green * LumaRange), Fixed(blue * LumaRange),
                blueRed, blueGreen, -blueRed - blueGreen, -redGreen - redBlue, redGreen, redBlue};
    }
    constexpr Matrix Bt601 = MatrixOf(0.299, 0.114), Bt709 = MatrixOf(0.2126, 0.0722);
    constexpr int LumaOffset = (16 << Shift) + (1 << (Shift - 1));
    // Chroma sums four pixels, so it shifts by two more.
    constexpr int ChromaShift = Shift + 2;
    constexpr int ChromaOffset = (128 << ChromaShift) + (1 << (ChromaShift - 1));
    constexpr std::size_t PixelBytes = 4;

    void ConvertLumaRow(const Matrix& matrix, const std::uint8_t* const source, const std::uint32_t width, std::uint8_t* const target) noexcept
    {
        for (std::uint32_t x = 0; x < width; ++x)
        {
            const std::uint8_t* const pixel = source + x * PixelBytes;
            target[x] = static_cast<std::uint8_t>(
                (matrix.lumaRed * pixel[0] + matrix.lumaGreen * pixel[1] + matrix.lumaBlue * pixel[2] + LumaOffset) >> Shift);
        }
    }

    void ConvertChromaRow(const Matrix& matrix, const std::uint8_t* const upper, const std::uint8_t* const lower, const std::uint32_t width,
        std::uint8_t* const target) noexcept
    {
        for (std::uint32_t x = 0; x < width; x += 2)
        {
            const std::size_t at = x * PixelBytes;
            const auto sum = [&](const std::size_t channel) noexcept {
                return upper[at + channel] + upper[at + PixelBytes + channel] + lower[at + channel] +
                    lower[at + PixelBytes + channel];
            };
            const int red = sum(0), green = sum(1), blue = sum(2);
            target[x] = static_cast<std::uint8_t>(
                (matrix.blueRed * red + matrix.blueGreen * green + matrix.blueBlue * blue + ChromaOffset) >> ChromaShift);
            target[x + 1] = static_cast<std::uint8_t>(
                (matrix.redRed * red + matrix.redGreen * green + matrix.redBlue * blue + ChromaOffset) >> ChromaShift);
        }
    }
}

void ConvertToNv12(const RgbaView& source, const std::uint32_t width, const std::uint32_t height,
    const std::span<std::uint8_t> target)
{
    const std::size_t stride = source.rowBytes, rowPixels = width * PixelBytes;
    const bool even = width % 2 == 0 && height % 2 == 0;
    const bool covered = rowPixels <= stride && source.pixels.size() >= stride * (height - 1) + rowPixels;
    if (!even || !covered || target.size() < Nv12Bytes(width, height))
        FailContract("An NV12 picture needs an even size inside its source and room for its bytes.");
    const Matrix matrix = UsesHdColors(height) ? Bt709 : Bt601;
    const std::uint8_t* const pixels = source.pixels.data();
    std::uint8_t* const chroma = target.data() + static_cast<std::size_t>(width) * height;
    for (std::uint32_t y = 0; y < height; ++y)
        ConvertLumaRow(matrix, pixels + y * stride, width, target.data() + static_cast<std::size_t>(y) * width);
    for (std::uint32_t y = 0; y < height; y += 2)
        ConvertChromaRow(
            matrix, pixels + y * stride, pixels + (y + 1) * stride, width, chroma + static_cast<std::size_t>(y / 2) * width);
}
} // namespace PhantomCore::VideoDetail

#pragma once

#include <Contract/ContractFailure.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

// CPU-owned image of a completed frame. Pixels are tightly packed RGBA bytes,
// four bytes per pixel, with rows running from the top of the image to the bottom.
// Channels contain the rendered output values without an additional color transform.
namespace PhantomCore
{
struct RgbaImage final
{
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<std::uint8_t> pixels;
};

// The image of a completed off-screen frame (IOffscreenRenderer::RenderImage), read where it already is instead of
// copied into an RgbaImage. The bytes are RgbaImage's, but a row starts every RowBytes() bytes, which may be more than
// the Width() * 4 bytes of its pixels. The image keeps the memory its pixels are in. For a frame of the renderer that
// is a readback buffer of the graphics device, which goes back to the renderer for a later frame when the image goes:
// hold an image only while it is read, and let every image go before the engine ends. Any thread may read an image
// and let it go.
class FrameImage final
{
public:
    // What the pixels of an image are in; it goes with the image.
    class Memory
    {
    public:
        Memory() = default;
        virtual ~Memory() = default;
        Memory(const Memory&) = delete;
        Memory& operator=(const Memory&) = delete;
    };

    // An image of pixels the caller made. Pixels that are not width * height * 4 bytes are a broken contract.
    explicit FrameImage(RgbaImage image) : width_(image.width), height_(image.height), rowBytes_(image.width * PixelBytes)
    {
        if (image.pixels.size() != static_cast<std::size_t>(rowBytes_) * height_)
            FailContract("A frame image needs four bytes for every pixel.");
        auto own = std::make_unique<OwnPixels>(std::move(image.pixels));
        pixels_ = own->pixels;
        memory_ = std::move(own);
    }
    // An image of the pixels in `memory`: `pixels` begins with the first row and ends with the last row's pixels.
    FrameImage(const std::uint32_t width, const std::uint32_t height, const std::uint32_t rowBytes,
        const std::span<const std::uint8_t> pixels, std::unique_ptr<Memory> memory) noexcept
        : width_(width), height_(height), rowBytes_(rowBytes), pixels_(pixels), memory_(std::move(memory))
    {
    }
    FrameImage(FrameImage&&) noexcept = default;
    FrameImage& operator=(FrameImage&&) noexcept = default;
    FrameImage(const FrameImage&) = delete;
    FrameImage& operator=(const FrameImage&) = delete;

    [[nodiscard]] std::uint32_t Width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t Height() const noexcept { return height_; }
    // Bytes from the start of one row to the start of the next.
    [[nodiscard]] std::uint32_t RowBytes() const noexcept { return rowBytes_; }
    // Every row, from the first row's start to the end of the last row's pixels.
    [[nodiscard]] std::span<const std::uint8_t> Pixels() const noexcept { return pixels_; }
    // The Width() * 4 bytes of one row; `row` is below Height().
    [[nodiscard]] std::span<const std::uint8_t> Row(const std::uint32_t row) const noexcept
    {
        return pixels_.subspan(static_cast<std::size_t>(row) * rowBytes_, static_cast<std::size_t>(width_) * PixelBytes);
    }

private:
    static constexpr std::uint32_t PixelBytes = 4;
    struct OwnPixels final : Memory
    {
        explicit OwnPixels(std::vector<std::uint8_t> bytes) noexcept : pixels(std::move(bytes)) {}
        const std::vector<std::uint8_t> pixels;
    };

    std::uint32_t width_{};
    std::uint32_t height_{};
    std::uint32_t rowBytes_{};
    std::span<const std::uint8_t> pixels_; // style-allow(reference-member): views memory_, this object's own
    std::unique_ptr<Memory> memory_;
};

} // namespace PhantomCore

#pragma once

#include <cstdint>
#include <filesystem>

// Reading an image file no larger than it is drawn: a caller that knows the screen pixels an image covers asks for
// just enough of them, and the file is scaled while it is decoded. Requests are grouped in size steps, so a window
// resized by a few pixels reuses the image it has (its mip levels draw it smaller).
namespace PhantomCore
{
// The screen pixel box an image is read to cover. {0, 0} keeps the file's own size; nothing is ever enlarged.
struct ImageFit final
{
    std::uint32_t coverWidth{};
    std::uint32_t coverHeight{};
    friend bool operator==(const ImageFit &, const ImageFit &) = default;
};

// A file and the box it is read to cover (PrepareImages, ReleasePreparedImages).
struct ImageRequest final
{
    std::filesystem::path path;
    ImageFit fit{};
};

inline constexpr std::uint32_t MinimumImageFitStep = 64;

// The size step of a fit: the long side of its box rounded up to a power of two, at least MinimumImageFitStep;
// 0 for a fit that keeps the file's size.
[[nodiscard]] std::uint32_t ImageFitStep(ImageFit fit) noexcept;

struct ImageExtent final
{
    std::uint32_t width{};
    std::uint32_t height{};
    friend bool operator==(const ImageExtent &, const ImageExtent &) = default;
};

// The size a width x height file is read at for step: scaled, keeping its ratio, so its short side is step (rounded
// up). A step of 0, or one the short side does not exceed, keeps the size. A square of step on each side is covered
// whatever the box's own ratio, so one step serves every box it was made from.
[[nodiscard]] ImageExtent ImageFitExtent(std::uint32_t width, std::uint32_t height, std::uint32_t step) noexcept;

// Whether an image read at heldStep serves a request for wantedStep. heldReduced says the read came out smaller
// than the file's own size read (TextureInfo::reduced). One that was not reduced (step 0, or a step the file did not
// exceed) serves every request; a reduced one serves any request no larger than its own step (its mip levels draw
// it smaller).
[[nodiscard]] bool ImageStepCovers(std::uint32_t heldStep, bool heldReduced, std::uint32_t wantedStep) noexcept;

} // namespace PhantomCore

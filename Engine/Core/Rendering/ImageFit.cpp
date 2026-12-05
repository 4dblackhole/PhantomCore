#include "Rendering/ImageFit.h"

#include <algorithm>
#include <limits>

namespace PhantomCore
{
std::uint32_t ImageFitStep(const ImageFit fit) noexcept
{
    const std::uint32_t longSide = std::max(fit.coverWidth, fit.coverHeight);
    if (longSide == 0)
        return 0;
    constexpr std::uint32_t Largest = 1U << 31;
    std::uint32_t step = MinimumImageFitStep;
    while (step < longSide && step < Largest)
        step *= 2;
    return step;
}

ImageExtent ImageFitExtent(const std::uint32_t width, const std::uint32_t height, const std::uint32_t step) noexcept
{
    const std::uint32_t shortSide = std::min(width, height);
    if (step == 0 || shortSide <= step)
        return {width, height};
    // Rounded up, so the short side is exactly step and the long side never falls below its share.
    const auto scaled = [shortSide, step](const std::uint32_t side) {
        const std::uint64_t value = (static_cast<std::uint64_t>(side) * step + shortSide - 1) / shortSide;
        return static_cast<std::uint32_t>(std::clamp<std::uint64_t>(value, 1, std::numeric_limits<std::uint32_t>::max()));
    };
    return {scaled(width), scaled(height)};
}

bool ImageStepCovers(const std::uint32_t heldStep, const bool heldReduced, const std::uint32_t wantedStep) noexcept
{
    if (!heldReduced)
        return true;
    return wantedStep != 0 && heldStep >= wantedStep;
}

} // namespace PhantomCore

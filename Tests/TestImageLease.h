#pragma once

#include "PhantomCore.h"

#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

// The lease of an image a test wrote itself: an image that does not load fails the test with its reason.
inline PhantomCore::ImageLease RequireImageLease(PhantomCore::ScreenVisual2DManager& manager,
                                                const std::filesystem::path& path, const PhantomCore::ImageFit fit = {})
{
    std::variant<PhantomCore::ImageLease, std::string> leased = manager.TryLeaseImage(path, fit);
    if (const std::string* const failure = std::get_if<std::string>(&leased))
        throw std::runtime_error(*failure);
    return std::get<PhantomCore::ImageLease>(std::move(leased));
}

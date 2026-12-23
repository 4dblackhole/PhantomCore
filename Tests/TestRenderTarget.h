#pragma once

#include "PhantomCore.h"

#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

// The render target of a test that leaves the texture heap room for it: one that is not made fails the test with
// its reason.
inline PhantomCore::RenderTargetTextureHandle RequireRenderTarget(
    std::variant<PhantomCore::RenderTargetTextureHandle, std::string> made)
{
    if (const std::string* const failure = std::get_if<std::string>(&made))
        throw std::runtime_error(*failure);
    return std::get<PhantomCore::RenderTargetTextureHandle>(std::move(made));
}

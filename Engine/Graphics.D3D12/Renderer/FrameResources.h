#pragma once

#include "../../Math/Math.h"

#include <cstdint>

namespace PhantomCore
{
namespace D3D12Detail
{
    // One definition for swap-chain buffers and every fence-protected arena.
    inline constexpr std::uint32_t FrameCount = 2;
    // The clip rectangle the shaders get for a draw without one: {left, top, right, bottom} past every target.
    inline constexpr Float4 WholeTarget{-1.0e9F, -1.0e9F, 1.0e9F, 1.0e9F};
}

} // namespace PhantomCore

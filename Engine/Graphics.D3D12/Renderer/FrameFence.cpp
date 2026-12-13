#include "Renderer/FrameFence.h"

#include <algorithm>
#include <utility>

namespace PhantomCore::D3D12Detail
{
void FrameFence::Attach(Microsoft::WRL::ComPtr<ID3D12Fence> fence) noexcept
{
    fence_ = std::move(fence);
    submitted_ = 0;
    recording_ = false;
}

void FrameFence::Reset() noexcept
{
    Attach({});
}

void FrameFence::FrameSubmitted() noexcept
{
    ++submitted_;
    recording_ = false;
}

std::uint64_t FrameFence::CompletedValue() const noexcept
{
    return fence_ == nullptr ? 0 : std::min<std::uint64_t>(fence_->GetCompletedValue(), submitted_);
}

} // namespace PhantomCore::D3D12Detail

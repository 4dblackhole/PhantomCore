#pragma once

#include "System/Borrowed.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>

namespace PhantomCore
{
namespace D3D12Detail
{
    // Which frames the GPU has finished: the fence that each frame signals once its commands are submitted, and the
    // values of the frame being recorded and of the last one submitted.
    //
    // A GPU object that frames may sample is marked with LastUseValue when its owner lets it go; once CompletedValue
    // has reached the mark, no frame reads it any more. Asking never waits.
    //
    // Only a frame's submission signals this fence (FrameSubmitted). A wait for the whole queue has a fence of its
    // own: sharing the values would let such a wait, made while a frame is recorded, pass for the end of that frame,
    // whose commands the GPU has not even seen.
    //
    // D3D12Renderer owns it and lends it to the render features, which it declares after it.
    class FrameFence final
    {
    public:
        // Takes a new fence at value 0: no frame has begun.
        void Attach(Microsoft::WRL::ComPtr<ID3D12Fence> fence) noexcept;
        void Reset() noexcept;

        // The frame's command list is open: from here it may name any GPU object. Called before anything is recorded
        // or released for the frame. A frame that is begun and never submitted stays the one being recorded.
        void FrameBegun() noexcept { recording_ = true; }
        // The value to signal after the frame's commands are submitted.
        [[nodiscard]] std::uint64_t FrameValue() const noexcept { return submitted_ + 1; }
        // The queue took the commands and then the signal of FrameValue. The only end of a recorded frame: a signal
        // that failed leaves the frame unfinished for good, which is safe.
        void FrameSubmitted() noexcept;

        // The value that is complete when no frame begun so far can still read an object released now.
        [[nodiscard]] std::uint64_t LastUseValue() const noexcept { return recording_ ? FrameValue() : submitted_; }
        // The value of the last frame the GPU has finished. Never past the last submitted frame, whatever the fence
        // reads: a removed device completes it to UINT64_MAX.
        [[nodiscard]] std::uint64_t CompletedValue() const noexcept;

        [[nodiscard]] ID3D12Fence* Get() const noexcept { return fence_.Get(); }
        // Lends this object to Borrowed (see BorrowAnchor).
        [[nodiscard]] const BorrowAnchor& Borrows() const noexcept { return borrows_; }

    private:
        Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
        std::uint64_t submitted_{};
        bool recording_{};
        // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
        [[msvc::no_unique_address]] BorrowAnchor borrows_;
    };
}

} // namespace PhantomCore

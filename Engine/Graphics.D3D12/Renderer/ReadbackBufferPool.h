#pragma once

#include "Rendering/OffscreenRendering.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

// The readback buffers of off-screen frame images (FrameImage), used again instead of made for every frame.
// A buffer has one owner at a time: the pool while it is idle, then a PooledReadback, which the readback queue holds
// while the frame is drawn and the image holds while it is read. Whoever lets the PooledReadback go, on any thread,
// gives the buffer back.
namespace PhantomCore
{
class ReadbackBufferPool;

// One buffer out of the pool. It goes back when this goes; once the pool is gone it is only released.
class PooledReadback final
{
public:
    PooledReadback() noexcept = default;
    ~PooledReadback();
    PooledReadback(PooledReadback&& other) noexcept = default;
    PooledReadback& operator=(PooledReadback&& other) noexcept;
    PooledReadback(const PooledReadback&) = delete;
    PooledReadback& operator=(const PooledReadback&) = delete;

    // Null when this holds nothing.
    [[nodiscard]] ID3D12Resource* Get() const noexcept { return buffer_.Get(); }
    [[nodiscard]] explicit operator bool() const noexcept { return buffer_ != nullptr; }

private:
    friend class ReadbackBufferPool;
    PooledReadback(Microsoft::WRL::ComPtr<ID3D12Resource> buffer, std::weak_ptr<ReadbackBufferPool> home) noexcept
        : buffer_(std::move(buffer)), home_(std::move(home))
    {
    }
    void GiveBack() noexcept;

    Microsoft::WRL::ComPtr<ID3D12Resource> buffer_;
    // Weak: the pool goes with the renderer, and an image may be let go after that.
    std::weak_ptr<ReadbackBufferPool> home_;
};

// Made by std::make_shared: the buffers it hands out know it weakly (see FrameImageReadbackQueue::frameImages_).
class ReadbackBufferPool final : public std::enable_shared_from_this<ReadbackBufferPool>
{
public:
    static constexpr std::size_t MaxIdle = IOffscreenRenderer::MaxIdleImageBuffers;

    // An idle buffer of bufferSize bytes; empty when there is none, and the caller makes one (Adopt). Buffers of
    // bufferSize are kept from now on, and idle ones of another size are released.
    [[nodiscard]] PooledReadback Take(std::uint64_t bufferSize) noexcept;
    // A buffer the caller made for the size of the last Take.
    [[nodiscard]] PooledReadback Adopt(Microsoft::WRL::ComPtr<ID3D12Resource> buffer) noexcept;
    // Releases the idle buffers and keeps none that comes back, until the next Take: the end of a series of frames.
    void ReleaseIdle() noexcept;
    // Not const: it takes the lock.
    [[nodiscard]] OffscreenImageBuffers Count() noexcept;

private:
    friend class PooledReadback;
    void Return(Microsoft::WRL::ComPtr<ID3D12Resource> buffer) noexcept;

    // Guards everything below: images are let go on other threads.
    std::mutex mutex_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, MaxIdle> idle_;
    std::size_t idleCount_{};
    // The size of the buffers kept; 0 keeps none.
    std::uint64_t bufferSize_{};
    std::uint32_t held_{};
    std::uint64_t made_{};
};

} // namespace PhantomCore

#include "Renderer/ReadbackBufferPool.h"

#include <utility>

namespace PhantomCore
{
using Microsoft::WRL::ComPtr;

PooledReadback::~PooledReadback()
{
    GiveBack();
}

PooledReadback& PooledReadback::operator=(PooledReadback&& other) noexcept
{
    if (this != &other)
    {
        GiveBack();
        buffer_ = std::move(other.buffer_);
        home_ = std::move(other.home_);
    }
    return *this;
}

void PooledReadback::GiveBack() noexcept
{
    if (buffer_ == nullptr)
        return;
    if (const std::shared_ptr<ReadbackBufferPool> home = home_.lock())
        home->Return(std::move(buffer_));
    buffer_.Reset();
}

PooledReadback ReadbackBufferPool::Take(const std::uint64_t bufferSize) noexcept
{
    // Released after the lock: a buffer's release may take a while in the driver.
    std::array<ComPtr<ID3D12Resource>, MaxIdle> released;
    ComPtr<ID3D12Resource> taken;
    {
        const std::scoped_lock lock(mutex_);
        if (bufferSize != bufferSize_)
        {
            released = std::exchange(idle_, {});
            idleCount_ = 0;
            bufferSize_ = bufferSize;
        }
        if (idleCount_ == 0)
            return {};
        taken = std::move(idle_[--idleCount_]);
        ++held_;
    }
    return {std::move(taken), weak_from_this()};
}

PooledReadback ReadbackBufferPool::Adopt(ComPtr<ID3D12Resource> buffer) noexcept
{
    {
        const std::scoped_lock lock(mutex_);
        ++held_;
        ++made_;
    }
    return {std::move(buffer), weak_from_this()};
}

void ReadbackBufferPool::Return(ComPtr<ID3D12Resource> buffer) noexcept
{
    const std::uint64_t size = buffer->GetDesc().Width;
    const std::scoped_lock lock(mutex_);
    --held_;
    if (size == bufferSize_ && idleCount_ < MaxIdle)
        idle_[idleCount_++] = std::move(buffer);
}

void ReadbackBufferPool::ReleaseIdle() noexcept
{
    std::array<ComPtr<ID3D12Resource>, MaxIdle> released;
    const std::scoped_lock lock(mutex_);
    released = std::exchange(idle_, {});
    idleCount_ = 0;
    bufferSize_ = 0;
}

OffscreenImageBuffers ReadbackBufferPool::Count() noexcept
{
    const std::scoped_lock lock(mutex_);
    return {held_, static_cast<std::uint32_t>(idleCount_), made_};
}

} // namespace PhantomCore

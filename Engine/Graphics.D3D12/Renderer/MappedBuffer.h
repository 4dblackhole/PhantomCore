#pragma once

#include "Renderer/D3D12Error.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstddef>
#include <utility>

namespace PhantomCore
{
namespace D3D12Detail
{
    // A buffer resource has one subresource.
    inline constexpr UINT BufferSubresource = 0;

    // Owns an upload-heap buffer that stays mapped for the CPU while it is held: the frame arenas the CPU
    // writes instances into. Reset, Release and destruction unmap it, so the mapped address never outlives
    // the mapping.
    class MappedBuffer final
    {
    public:
        MappedBuffer() noexcept = default;
        // Maps subresource 0 of resource. readRange as for ID3D12Resource::Map; operation names a failure.
        MappedBuffer(Microsoft::WRL::ComPtr<ID3D12Resource> resource, const D3D12_RANGE* readRange,
            const char* operation)
        {
            void* data = nullptr;
            ThrowIfFailed(resource->Map(BufferSubresource, readRange, &data), operation);
            resource_ = std::move(resource);
            data_ = static_cast<std::byte*>(data);
        }
        ~MappedBuffer() { Reset(); }
        MappedBuffer(MappedBuffer&& other) noexcept
            : resource_(std::move(other.resource_)), data_(std::exchange(other.data_, nullptr))
        {
        }
        MappedBuffer& operator=(MappedBuffer&& other) noexcept
        {
            if (this != &other)
            {
                Reset();
                resource_ = std::move(other.resource_);
                data_ = std::exchange(other.data_, nullptr);
            }
            return *this;
        }
        MappedBuffer(const MappedBuffer&) = delete;
        MappedBuffer& operator=(const MappedBuffer&) = delete;

        [[nodiscard]] ID3D12Resource* Resource() const noexcept { return resource_.Get(); }
        [[nodiscard]] std::byte* Data() const noexcept { return data_; }
        [[nodiscard]] explicit operator bool() const noexcept { return resource_ != nullptr; }

        // Unmaps the buffer and hands it over, for a caller that keeps it until the GPU is done with it.
        [[nodiscard]] Microsoft::WRL::ComPtr<ID3D12Resource> Release() noexcept
        {
            Unmap();
            return std::move(resource_);
        }
        void Reset() noexcept
        {
            Unmap();
            resource_.Reset();
        }

    private:
        void Unmap() noexcept
        {
            if (resource_ != nullptr && data_ != nullptr)
                resource_->Unmap(BufferSubresource, nullptr);
            data_ = nullptr;
        }

        Microsoft::WRL::ComPtr<ID3D12Resource> resource_;
        // style-allow(raw-pointer-member): the CPU address of resource_'s mapping, which Unmap clears.
        std::byte* data_{};
    };

    // Maps a borrowed buffer for one scope and unmaps it at the end, for a one-time upload or readback.
    // Failure is a value (Result), so a caller that treats it as an outcome need not catch.
    class ScopedMap final
    {
    public:
        // cpuWrites: false tells Unmap the CPU wrote nothing (a readback).
        ScopedMap(ID3D12Resource& resource, const D3D12_RANGE* readRange, const bool cpuWrites) noexcept
            : resource_(resource), cpuWrites_(cpuWrites)
        {
            void* data = nullptr;
            result_ = resource_.Map(BufferSubresource, readRange, &data);
            if (SUCCEEDED(result_))
                data_ = static_cast<std::byte*>(data);
        }
        ~ScopedMap()
        {
            if (data_ == nullptr)
                return;
            const D3D12_RANGE noWrites{0, 0};
            resource_.Unmap(BufferSubresource, cpuWrites_ ? nullptr : &noWrites);
        }
        ScopedMap(const ScopedMap&) = delete;
        ScopedMap& operator=(const ScopedMap&) = delete;

        [[nodiscard]] HRESULT Result() const noexcept { return result_; }
        // Null when Map failed.
        [[nodiscard]] std::byte* Data() const noexcept { return data_; }

    private:
        // Borrowed: the caller's buffer outlives this scope.
        ID3D12Resource& resource_;
        const bool cpuWrites_;
        HRESULT result_{};
        // style-allow(raw-pointer-member): the CPU address of the mapping, unmapped by the destructor.
        std::byte* data_{};
    };
}

} // namespace PhantomCore

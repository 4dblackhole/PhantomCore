#pragma once

#include "Renderer/D3D12Error.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstddef>
#include <span>
#include <utility>

namespace PhantomCore
{
namespace D3D12Detail
{
    // A buffer resource has one subresource.
    inline constexpr UINT BufferSubresource = 0;

    // The bytes of a mapped buffer: from the mapped address to the end of the buffer.
    [[nodiscard]] inline std::span<std::byte> MappedBytes(ID3D12Resource& resource, void* const data) noexcept
    {
        return {static_cast<std::byte*>(data), static_cast<std::size_t>(resource.GetDesc().Width)};
    }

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
            data_ = MappedBytes(*resource.Get(), data);
            resource_ = std::move(resource);
        }
        ~MappedBuffer() { Reset(); }
        MappedBuffer(MappedBuffer&& other) noexcept
            : resource_(std::move(other.resource_)), data_(std::exchange(other.data_, {}))
        {
        }
        MappedBuffer& operator=(MappedBuffer&& other) noexcept
        {
            if (this != &other)
            {
                Reset();
                resource_ = std::move(other.resource_);
                data_ = std::exchange(other.data_, {});
            }
            return *this;
        }
        MappedBuffer(const MappedBuffer&) = delete;
        MappedBuffer& operator=(const MappedBuffer&) = delete;

        [[nodiscard]] ID3D12Resource* Resource() const noexcept { return resource_.Get(); }
        // Empty when nothing is mapped.
        [[nodiscard]] std::span<std::byte> Data() const noexcept { return data_; }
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
            if (resource_ != nullptr && data_.data() != nullptr)
                resource_->Unmap(BufferSubresource, nullptr);
            data_ = {};
        }

        Microsoft::WRL::ComPtr<ID3D12Resource> resource_;
        // resource_'s mapping, which Unmap clears.
        std::span<std::byte> data_; // style-allow(reference-member): views resource_, this object's own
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
                data_ = MappedBytes(resource_, data);
        }
        ~ScopedMap()
        {
            if (FAILED(result_))
                return;
            const D3D12_RANGE noWrites{0, 0};
            resource_.Unmap(BufferSubresource, cpuWrites_ ? nullptr : &noWrites);
        }
        ScopedMap(const ScopedMap&) = delete;
        ScopedMap& operator=(const ScopedMap&) = delete;

        [[nodiscard]] HRESULT Result() const noexcept { return result_; }
        // Empty when Map failed.
        [[nodiscard]] std::span<std::byte> Data() const noexcept { return data_; }

    private:
        ID3D12Resource& resource_; // style-allow(reference-member): the caller's buffer, for this scope
        const bool cpuWrites_;
        HRESULT result_{};
        // The mapping, unmapped by the destructor.
        std::span<std::byte> data_; // style-allow(reference-member): resource_'s bytes, for this scope
    };
}

} // namespace PhantomCore

#pragma once

#include "Renderer/D3D12Error.h"

#include <d3d12.h>
#include <wrl/client.h>

namespace PhantomCore
{
namespace D3D12Detail
{
    // The one place a direct command allocator is made.
    //
    // While the D3D12 debug layer is on, CreateCommandAllocator on a removed device reads a null pointer inside the
    // layer instead of returning the removal, so the device is asked first and the loss is thrown like any failed
    // call. A device removed between the two calls can still end the process. The other create calls return the
    // removal themselves and need no check.
    [[nodiscard]] inline Microsoft::WRL::ComPtr<ID3D12CommandAllocator> CreateCommandAllocator(
        ID3D12Device& device, const char* operation)
    {
        ThrowIfFailed(device.GetDeviceRemovedReason(), operation);
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        ThrowIfFailed(
            device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator.GetAddressOf())),
            operation);
        return allocator;
    }
}

} // namespace PhantomCore

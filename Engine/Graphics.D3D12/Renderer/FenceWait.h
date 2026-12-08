#pragma once

#include <Windows.h>
#include <d3d12.h>

#include <cstdint>

namespace PhantomCore
{
namespace D3D12Detail
{
    // How often a fence wait wakes to ask whether the device was removed.
    inline constexpr DWORD FenceWaitSliceMilliseconds = 100;

    // Waits until fence reaches value.
    //
    // A removed device normally completes its fences: they read UINT64_MAX, every SetEventOnCompletion event fires
    // and an INFINITE wait returns. A GPU that hangs without the device being removed (TDR turned off, a driver
    // deadlock) never moves its fence, and an INFINITE wait would never return. So the wait wakes every slice and
    // returns the device-removed reason as soon as the device reports one (risk report item 10).
    //
    // S_OK means the fence reached the value. A wake-up counts only when the fence itself reached it: an earlier
    // wait that ended on the device check can leave the auto-reset event signalled.
    [[nodiscard]] inline HRESULT WaitForFenceValue(
        ID3D12Device& device, ID3D12Fence& fence, const HANDLE event, const std::uint64_t value) noexcept
    {
        if (fence.GetCompletedValue() >= value)
            return S_OK;
        if (const HRESULT armed = fence.SetEventOnCompletion(value, event); FAILED(armed))
            return armed;
        for (;;)
        {
            const DWORD waited = WaitForSingleObject(event, FenceWaitSliceMilliseconds);
            if (waited == WAIT_FAILED)
                return HRESULT_FROM_WIN32(GetLastError());
            if (fence.GetCompletedValue() >= value)
                return S_OK;
            if (const HRESULT removed = device.GetDeviceRemovedReason(); FAILED(removed))
                return removed;
        }
    }
}

} // namespace PhantomCore

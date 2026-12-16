#pragma once

#include "Diagnostics/EngineDiagnostics.h"
#include "System/HResult.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace PhantomCore
{
namespace D3D12Detail
{
    // The results a call returns once the device was removed, hung or reset.
    inline constexpr std::array<HRESULT, 4> DeviceLossResults{
        DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_HUNG, DXGI_ERROR_DEVICE_RESET, DXGI_ERROR_DRIVER_INTERNAL_ERROR};
    [[nodiscard]] inline bool IsDeviceLoss(const HRESULT result) noexcept
    {
        return std::ranges::find(DeviceLossResults, result) != DeviceLossResults.end();
    }

    // The text ThrowIfFailed reports, for a failure that is returned as a value instead (a file that does not
    // decode).
    [[nodiscard]] inline std::string FailureMessage(const HRESULT result, const char* operation)
    {
        return std::string(operation) + " failed with HRESULT " + FormatHResult(result) + ".";
    }

    // For a call whose failure is a real failure of the PC (a lost device, no memory, a driver error): the exception
    // Engine::Run reports, GraphicsDeviceLostError for a lost device (its report reads DRED). A call that fails only
    // through a bug uses RequireSucceeded (System/HResult.h). operation is a string literal: a lost device keeps it.
    inline void ThrowIfFailed(const HRESULT result, const char* operation)
    {
        if (!FAILED(result))
            return;
        const std::string message = FailureMessage(result, operation);
        if (IsDeviceLoss(result))
            // style-allow(throw): a real error (2-A): the device was lost; Engine::Run reports it with DRED.
            throw GraphicsDeviceLostError(operation, static_cast<std::uint32_t>(result), message);
        // style-allow(throw): a real error (2-A); Engine::Run reports it.
        throw std::runtime_error(message);
    }
}

} // namespace PhantomCore

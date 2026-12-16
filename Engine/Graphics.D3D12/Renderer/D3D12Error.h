#pragma once

#include "Diagnostics/EngineDiagnostics.h"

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
    // Every D3D12, DXGI, DirectWrite and WIC failure reports the HRESULT in the
    // same eight-digit hexadecimal form used by Microsoft documentation.
    [[nodiscard]] inline std::string FormatHResult(const HRESULT result)
    {
        constexpr char digits[] = "0123456789ABCDEF";
        std::string text = "0x00000000";
        const auto bits = static_cast<std::uint32_t>(result);
        for (std::size_t index = 0; index < 8; ++index)
        {
            const std::size_t shift = (7 - index) * 4;
            text[index + 2] = digits[(bits >> shift) & 0xF];
        }
        return text;
    }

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

    // operation is a string literal: a lost device keeps the pointer.
    inline void ThrowIfFailed(const HRESULT result, const char* operation)
    {
        if (!FAILED(result))
            return;
        const std::string message = FailureMessage(result, operation);
        if (IsDeviceLoss(result))
            throw GraphicsDeviceLostError(operation, static_cast<std::uint32_t>(result), message);
        throw std::runtime_error(message);
    }
}

} // namespace PhantomCore

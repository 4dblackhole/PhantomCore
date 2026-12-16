#pragma once

// HRESULT failures of Win32, COM, WIC, DirectWrite, DXGI and D3D12 calls, sorted as the engine's error design says
// (Docs/EngineOverview.md): one the caller can meet is returned as a value; one only a bug can cause is a broken
// contract (RequireSucceeded); a real failure of the PC (a lost device, no memory, a start that cannot happen) is an
// exception that Engine::Run reports (D3D12Detail::ThrowIfFailed for graphics).
#include "Contract/ContractFailure.h"

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <source_location>
#include <string>
#include <string_view>

namespace PhantomCore
{
    // The eight hexadecimal digits Microsoft's documentation writes an HRESULT with, after "0x".
    [[nodiscard]] constexpr std::array<char, 10> HResultDigits(const HRESULT result) noexcept
    {
        constexpr char digits[] = "0123456789ABCDEF";
        std::array<char, 10> text{'0', 'x'};
        const auto bits = static_cast<std::uint32_t>(result);
        for (std::size_t index = 0; index < 8; ++index)
            text[index + 2] = digits[(bits >> ((7 - index) * 4)) & 0xF];
        return text;
    }

    // "0x887A0005": every failure the engine reports names its HRESULT in this one form.
    [[nodiscard]] inline std::string FormatHResult(const HRESULT result)
    {
        const auto text = HResultDigits(result);
        return {text.begin(), text.end()};
    }

    // For a call that fails only when the code calling it is wrong (E_INVALIDARG, E_POINTER, DXGI_ERROR_INVALID_CALL,
    // closing a list the engine recorded itself): a failure ends the program as a broken contract, "<operation> failed
    // with HRESULT 0x........". `operation` names the call. Allocates nothing.
    inline void RequireSucceeded(const HRESULT result, const std::string_view operation,
                                 const std::source_location where = std::source_location::current()) noexcept
    {
        if (SUCCEEDED(result))
            return;
        constexpr std::string_view failed = " failed with HRESULT ";
        std::array<char, 256> what{};
        std::size_t length = 0;
        const auto append = [&](const std::string_view text) noexcept {
            const std::size_t count = text.size() < what.size() - length ? text.size() : what.size() - length;
            text.copy(what.data() + length, count);
            length += count;
        };
        const auto digits = HResultDigits(result);
        append(operation);
        append(failed);
        append(std::string_view(digits.data(), digits.size()));
        append(".");
        FailContract(std::string_view(what.data(), length), where);
    }
} // namespace PhantomCore

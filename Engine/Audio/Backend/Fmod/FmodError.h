#pragma once

#include <fmod_errors.h>

#include <string>
#include <string_view>

namespace PhantomCore
{
namespace FmodDetail
{
    [[nodiscard]] inline std::string MakeFmodError(const std::string_view operation, const FMOD_RESULT result)
    {
        return std::string(operation) + " failed: " +
            FMOD_ErrorString(result) + " (" +
            std::to_string(static_cast<int>(result)) + ")";
    }
}

} // namespace PhantomCore

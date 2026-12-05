#pragma once

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <string>

namespace PhantomCore
{
namespace Visual2DDetail
{
    [[nodiscard]] inline std::wstring ImageCacheKey(const std::filesystem::path& path)
    {
        std::wstring key = path.lexically_normal().generic_wstring();
        std::ranges::transform(key, key.begin(), [](const wchar_t character)
        {
            return static_cast<wchar_t>(std::towlower(character));
        });
        return key;
    }

    // The key of a file read at a size step (ImageFitStep); step 0, the file's own size, keeps the path's key. '|'
    // cannot appear in a Windows path, so no path's key matches another's stepped key.
    [[nodiscard]] inline std::wstring ImageCacheKey(const std::filesystem::path& path, const std::uint32_t step)
    {
        std::wstring key = ImageCacheKey(path);
        if (step != 0)
            key += L'|' + std::to_wstring(step);
        return key;
    }
}

} // namespace PhantomCore

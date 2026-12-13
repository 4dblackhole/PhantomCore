#include "Rendering/ImageFileStamp.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace PhantomCore
{
std::optional<ImageFileStamp> ReadImageFileStamp(const std::filesystem::path &path) noexcept
{
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
        return std::nullopt;
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        return std::nullopt;
    const ULARGE_INTEGER size{{data.nFileSizeLow, data.nFileSizeHigh}};
    const ULARGE_INTEGER written{{data.ftLastWriteTime.dwLowDateTime, data.ftLastWriteTime.dwHighDateTime}};
    return ImageFileStamp{size.QuadPart, static_cast<std::int64_t>(written.QuadPart)};
}

} // namespace PhantomCore

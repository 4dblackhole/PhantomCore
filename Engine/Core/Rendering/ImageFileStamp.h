#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>

namespace PhantomCore
{
// What tells one version of an image file from another without reading it: its size and last write time. A file
// replaced by one with both the same is not noticed.
struct ImageFileStamp final
{
    std::uint64_t size{};
    // The file system's last write time, 100 ns units (FILETIME).
    std::int64_t writeTime{};
    friend bool operator==(const ImageFileStamp &, const ImageFileStamp &) = default;
};

// The stamp path has now; empty for a path that is missing, unreadable or a folder. One attribute query: the file is
// not opened, so it is never locked.
[[nodiscard]] std::optional<ImageFileStamp> ReadImageFileStamp(const std::filesystem::path &path) noexcept;

} // namespace PhantomCore

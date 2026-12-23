#pragma once

#include <filesystem>

namespace PhantomCore
{
// A file being written: it has a temporary name beside its final one and is removed unless Commit renames it into
// place, so the final path never holds a half-written file. Close the file before Commit. The public header does not
// include it.
class PendingFile final
{
public:
    explicit PendingFile(std::filesystem::path path);
    ~PendingFile();
    PendingFile(const PendingFile&) = delete;
    PendingFile& operator=(const PendingFile&) = delete;

    // Where to write; the file's folder is the final one's.
    [[nodiscard]] const std::filesystem::path& TemporaryPath() const noexcept { return temporary_; }
    // Makes the missing folders. The HRESULT of what failed, or S_OK.
    [[nodiscard]] long CreateFolder() const;
    // Gives the file its final name and returns the HRESULT. A file that is already there stays, and this one fails.
    [[nodiscard]] long Commit() noexcept;

private:
    const std::filesystem::path path_;
    const std::filesystem::path temporary_;
    bool committed_{};
};

} // namespace PhantomCore

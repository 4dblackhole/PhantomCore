#include "System/PendingFile.h"

#include <Windows.h>

#include <system_error>
#include <utility>

namespace PhantomCore
{
PendingFile::PendingFile(std::filesystem::path path)
    : path_(std::move(path)), temporary_(path_.parent_path() / (L"." + path_.filename().wstring() + L".tmp"))
{
}

PendingFile::~PendingFile()
{
    if (!committed_)
        static_cast<void>(DeleteFileW(temporary_.c_str()));
}

long PendingFile::CreateFolder() const
{
    std::error_code error;
    if (const auto folder = path_.parent_path(); !folder.empty())
        std::filesystem::create_directories(folder, error);
    return error ? HRESULT_FROM_WIN32(static_cast<DWORD>(error.value())) : S_OK;
}

long PendingFile::Commit() noexcept
{
    // Without MOVEFILE_REPLACE_EXISTING an existing file at the path stays and the rename fails.
    if (!MoveFileExW(temporary_.c_str(), path_.c_str(), MOVEFILE_WRITE_THROUGH))
        return HRESULT_FROM_WIN32(GetLastError());
    committed_ = true;
    return S_OK;
}

} // namespace PhantomCore

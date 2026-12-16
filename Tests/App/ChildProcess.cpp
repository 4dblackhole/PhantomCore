#include "ChildProcess.h"

#include <Windows.h>

#include <memory>

namespace
{
    constexpr DWORD ChildWaitMilliseconds = 60000;
    constexpr UINT TimedOutExitCode = 99;
}

std::optional<ChildResult> RunThisExecutable(const std::string_view flag, const std::string_view kind)
{
    SECURITY_ATTRIBUTES inherit{static_cast<DWORD>(sizeof(SECURITY_ATTRIBUTES)), nullptr, TRUE};
    HANDLE readEnd{};
    HANDLE writeEnd{};
    if (!CreatePipe(&readEnd, &writeEnd, &inherit, 0))
        return std::nullopt;
    const std::unique_ptr<void, decltype(&CloseHandle)> reader(readEnd, &CloseHandle);
    std::unique_ptr<void, decltype(&CloseHandle)> writer(writeEnd, &CloseHandle);
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(executable) + L"\" " + std::wstring(flag.begin(), flag.end()) + L" " +
                           std::wstring(kind.begin(), kind.end());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdError = writeEnd;
    startup.hStdOutput = writeEnd;
    startup.hStdInput = nullptr;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                        &process))
        return std::nullopt;
    const std::unique_ptr<void, decltype(&CloseHandle)> processHandle(process.hProcess, &CloseHandle);
    const std::unique_ptr<void, decltype(&CloseHandle)> threadHandle(process.hThread, &CloseHandle);
    // The child holds its own copy; closing ours lets ReadFile see the end once the child is gone.
    writer.reset();
    ChildResult result;
    char buffer[4096]{};
    DWORD read = 0;
    while (ReadFile(readEnd, buffer, sizeof(buffer), &read, nullptr) && read > 0)
        result.output.append(buffer, read);
    if (WaitForSingleObject(process.hProcess, ChildWaitMilliseconds) != WAIT_OBJECT_0)
    {
        TerminateProcess(process.hProcess, TimedOutExitCode);
        return std::nullopt;
    }
    DWORD exitCode = 0;
    GetExitCodeProcess(process.hProcess, &exitCode);
    result.exitCode = exitCode;
    return result;
}

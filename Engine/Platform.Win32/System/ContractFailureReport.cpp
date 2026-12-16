#include "System/ContractFailureReport.h"

#include "System/CrashDump.h"

#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>

namespace PhantomCore
{
void ReportContractFailureToCrashDump(const std::string_view report) noexcept
{
    static_cast<void>(std::fwrite(report.data(), 1, report.size(), stderr));
    static_cast<void>(std::fputc('\n', stderr));
    static_cast<void>(std::fflush(stderr));
    // The debugger takes text that ends in a null: the report goes over in pieces of a fixed buffer.
    char piece[512];
    for (std::size_t offset = 0; offset < report.size();)
    {
        const std::size_t count = std::min(report.size() - offset, sizeof(piece) - 1);
        static_cast<void>(report.copy(piece, count, offset));
        piece[count] = '\0';
        OutputDebugStringA(piece);
        offset += count;
    }
    OutputDebugStringA("\n");
    // A tester's run has no console or debugger: the crash dump and the game's log keep the report instead.
    NoteCrashCause(report);
}
} // namespace PhantomCore

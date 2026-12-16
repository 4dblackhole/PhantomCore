#pragma once

// A broken contract's report for a program that runs the crash dump service. FailContract and a broken borrow hand
// their report to the program's ReportContractFailure (Shared/Contract/ContractFailure.h);
// such a program defines it by forwarding here.

#include <Contract/ContractFailure.h>

#include <string_view>

namespace PhantomCore
{
// Writes the report to stderr and to the debugger now and notes it as the crash cause (NoteCrashCause): the dump that
// std::terminate then writes carries it as its comment, and the dump observer gets it as CrashDumpReport::cause.
// Without a crash dump service only stderr and the debugger see it. Any thread; it does not allocate or throw.
void ReportContractFailureToCrashDump(std::string_view report) noexcept;
} // namespace PhantomCore

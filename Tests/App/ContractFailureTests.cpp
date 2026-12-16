#include "ContractFailureTests.h"
#include "ChildProcess.h"
#include "PhantomCore.h"

#include <iostream>
#include <string>

namespace
{
    // std::terminate ends an automated run through abort(): exit code 3, no window (ReportTestFailuresWithoutWindows).
    constexpr unsigned long AbortExitCode = 3;

    bool Check(const bool condition, const std::string &message)
    {
        if (!condition)
            std::cerr << "Contract failure test failed: " << message << '\n';
        return condition;
    }
} // namespace

int RunContractViolation(const std::string_view kind)
{
    if (kind == "broken")
        FailContract("a precondition broken on purpose");
    return 0;
}

int TestContractFailure()
{
    // A broken contract ends the child at once with its report: "contract failed: <what> at <file>(<line>) in <function>".
    const auto broken = RunThisExecutable("--contract-violation", "broken");
    bool passed = Check(broken.has_value(), "the child did not run or did not end in time.");
    if (broken)
    {
        passed = Check(broken->exitCode == AbortExitCode, "exit code " + std::to_string(broken->exitCode)) && passed;
        const bool named = broken->output.find("contract failed: a precondition broken on purpose at ") != std::string::npos;
        const bool placed = broken->output.find("ContractFailureTests.cpp(") != std::string::npos;
        passed = Check(named && placed, "the report names the contract and its place: " + broken->output) && passed;
    }
    // After a broken one, a child that breaks nothing ends normally and reports nothing.
    const auto kept = RunThisExecutable("--contract-violation", "none");
    const bool quiet = kept && kept->exitCode == 0 && kept->output.empty();
    passed = Check(quiet, "a child that keeps every contract ends with exit code 0 and no report.") && passed;
    if (passed)
        std::cout << "Contract failure: report, exit code and a clean run after it passed.\n";
    return passed ? 0 : 1;
}

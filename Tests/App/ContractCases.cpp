#include "ContractCases.h"
#include "ChildProcess.h"

#include <iostream>
#include <string>

namespace
{
    // std::terminate ends an automated run through abort(): exit code 3, no window (ReportTestFailuresWithoutWindows).
    constexpr unsigned long AbortExitCode = 3;
    constexpr std::string_view ContractOption = "--contract";

    [[nodiscard]] const ContractCase* Find(const std::string_view id)
    {
        for (const std::span<const ContractCase> table : ContractTables())
            for (const ContractCase &entry : table)
                if (std::string_view(entry.id) == id)
                    return &entry;
        return nullptr;
    }
} // namespace

int RunContractCase(const std::string_view id)
{
    const ContractCase *entry = Find(id);
    return entry != nullptr ? entry->run() : 0;
}

bool BreaksContract(const std::string_view id)
{
    const ContractCase *entry = Find(id);
    if (entry == nullptr)
    {
        std::cerr << "Contract case '" << id << "' is in no table of this executable.\n";
        return false;
    }
    const auto child = RunThisExecutable(ContractOption, id);
    if (!child)
    {
        std::cerr << "Contract case '" << id << "': the child did not run or did not end in time.\n";
        return false;
    }
    const std::string expected = "contract failed: " + std::string(entry->what) + " at ";
    const bool ended = child->exitCode == AbortExitCode;
    const bool reported = child->output.find(expected) != std::string::npos;
    if (!ended || !reported)
        std::cerr << "Contract case '" << id << "' did not end with its report (exit code " << child->exitCode
                  << "): " << child->output << '\n';
    return ended && reported;
}

bool BreaksEveryContract(const std::span<const ContractCase> cases, const std::string_view family)
{
    bool passed = true;
    for (const ContractCase &entry : cases)
        passed = BreaksContract(entry.id) && passed;
    // After the broken ones, a child that names no case ends cleanly and reports nothing.
    const auto kept = RunThisExecutable(ContractOption, "none");
    const bool clean = kept && kept->exitCode == 0 && kept->output.empty();
    if (!clean)
        std::cerr << family << ": a child that names no case must end with exit code 0 and no report.\n";
    passed = clean && passed;
    if (passed)
        std::cout << family << ": " << cases.size()
                  << " broken contracts end with exit code 3 and their report; a clean child after them passes.\n";
    return passed;
}

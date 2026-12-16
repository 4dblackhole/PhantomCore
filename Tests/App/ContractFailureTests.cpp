#include "ContractFailureTests.h"
#include "ChildProcess.h"
#include "PhantomCore.h"

#include <array>
#include <iostream>
#include <string>

namespace
{
    const std::array<ContractCase, 1> Cases{{
        {"broken", "a precondition broken on purpose", [] { FailContract("a precondition broken on purpose"); }},
    }};
} // namespace

std::span<const ContractCase> ContractFailureCases()
{
    return Cases;
}

int TestContractFailure()
{
    bool passed = BreaksEveryContract(Cases, "Contract failure");
    // The report also names the place that broke the contract: "<file>(<line>) in <function>".
    const auto broken = RunThisExecutable("--contract", "broken");
    const bool placed = broken && broken->output.find("ContractFailureTests.cpp(") != std::string::npos;
    if (!placed)
        std::cerr << "Contract failure test failed: the report does not name its place: "
                  << (broken ? broken->output : std::string("the child did not run")) << '\n';
    passed = placed && passed;
    return passed ? 0 : 1;
}

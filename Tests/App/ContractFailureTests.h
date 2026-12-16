#pragma once

#include "ContractCases.h"

#include <span>

// The cases of the contract mechanism itself (a precondition broken on purpose).
[[nodiscard]] std::span<const ContractCase> ContractFailureCases();
// Runs them in child processes and checks the exit code, the report and its place, and a clean child after them.
int TestContractFailure();

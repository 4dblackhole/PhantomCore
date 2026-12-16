#pragma once

#include <string_view>

// Breaks the contract `kind` names in this process (a child run of the test executable); "none" breaks nothing.
int RunContractViolation(std::string_view kind);
// Runs RunContractViolation in child processes and checks their exit codes and reports.
int TestContractFailure();

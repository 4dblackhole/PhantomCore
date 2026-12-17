#pragma once

#include <string_view>

// Breaks the engine contract `kind` names in this process (a child run of the device test executable); "none" breaks
// nothing.
int RunEngineContractViolation(std::string_view kind);
// Runs RunEngineContractViolation in child processes: each broken contract ends its child with exit code 3 and its
// report, and a child that breaks nothing ends cleanly.
int TestEngineContracts();

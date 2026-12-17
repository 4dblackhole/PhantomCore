#pragma once

#include "ContractCases.h"

#include <span>

// Engine contracts of the app, platform and scene features, each broken on purpose in a child of the device test
// executable ("--contract <id>").
[[nodiscard]] std::span<const ContractCase> EngineContractCases();
// Runs them in child processes: each ends its child with exit code 3 and its report, and a child that breaks nothing
// ends cleanly.
int TestEngineContracts();

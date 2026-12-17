#pragma once

#include "../App/ContractCases.h"

#include <span>

// Contracts of the Core System, Visual2D and Geometry features, each broken on purpose in a child of the test
// executable ("--contract <id>"). The MeshInstance cases need the SDK library, so the CPU test program leaves them out.
[[nodiscard]] std::span<const ContractCase> CoreContractCases();
// Runs them in child processes and checks each exit code and report.
int TestCoreContracts();

#pragma once

#include <string_view>

// Graphics preconditions broken on purpose, each in a child of the device test executable ("--graphics-contract <kind>"),
// so a test can check that the engine ends the process at once with its contract report.
int RunGraphicsContractViolation(std::string_view kind);
// Runs `kind` in a child: true when it ended through FailContract (exit code 3) with a report naming `what`.
[[nodiscard]] bool BreaksGraphicsContract(std::string_view kind, std::string_view what);

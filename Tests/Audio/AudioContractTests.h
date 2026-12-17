#pragma once

#include "../App/ContractCases.h"

#include <span>

// Audio contracts, each broken on purpose in a child of the device test executable ("--contract <id>"): a decode
// without a consumer and time-stretch input that is not whole frames of 1..32 channels or a rate of 0.5..2.0.
[[nodiscard]] std::span<const ContractCase> AudioContractCases();
// Runs them in child processes and checks each exit code and report.
int TestAudioContracts();

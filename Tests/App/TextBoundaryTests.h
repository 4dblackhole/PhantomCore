#pragma once

#include "ContractCases.h"

#include <span>

int TestTextBoundaries();
// The refused text values, each in a child process: "text:<refusal>".
[[nodiscard]] std::span<const ContractCase> TextContractCases();

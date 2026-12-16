#pragma once

#include <string_view>

int TestTextBoundaries();
// One refused text value in a child process (GraphicsContractTests, kind "text:<refusal>").
int RunTextContractViolation(std::string_view refusal);

#pragma once

#include "ContractCases.h"

#include <span>

int TestTextureLifetime();
// Texture preconditions broken on purpose, each in a child process: "texture-foreign-thread" and
// "texture-old-generation".
[[nodiscard]] std::span<const ContractCase> TextureContractCases();

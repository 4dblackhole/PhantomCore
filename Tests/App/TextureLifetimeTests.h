#pragma once
#include <string_view>

int TestTextureLifetime();
// A texture precondition broken on purpose in a child process (GraphicsContractTests): "texture-foreign-thread" or
// "texture-old-generation".
int RunTextureContractViolation(std::string_view kind);

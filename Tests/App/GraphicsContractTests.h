#pragma once

#include "ContractCases.h"

#include <span>

// Every graphics precondition broken on purpose, each in a child of the device test executable ("--contract <id>"): a
// frame image requested without an open frame, the texture cases (TextureLifetimeTests), the text cases
// (TextBoundaryTests) and the video file cases (VideoExportTests).
[[nodiscard]] std::span<const ContractCase> GraphicsContractCases();

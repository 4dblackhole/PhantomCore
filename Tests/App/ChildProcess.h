#pragma once

#include <optional>
#include <string>
#include <string_view>

// What a child run of this test executable left.
struct ChildResult
{
    unsigned long exitCode{};
    std::string output; // What it wrote to stderr and stdout.
};

// Runs this executable as "<flag> <kind>" without a window and waits for it. Nothing when it did not start or did not
// end within a minute (it is then ended).
[[nodiscard]] std::optional<ChildResult> RunThisExecutable(std::string_view flag, std::string_view kind);

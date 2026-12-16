#pragma once

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

// One contract broken on purpose: the case ends its process through FailContract, so a test runs it in a child of its
// own executable ("--contract <id>") and checks the exit code and the report. Every family of cases (core, engine,
// graphics, audio) is a table of these, and one launcher runs any of them.
struct ContractCase
{
    // The child's argument; unique in the executable.
    std::string id;
    // What FailContract is told: the report is "contract failed: <what> at <file>(<line>) in <function>".
    std::string_view what;
    // Breaks the contract. A case that returns did not break it (the parent reports that); its result is the child's exit code.
    std::function<int()> run;

    // `trigger` returns int (an exit code) or nothing.
    template <class Trigger>
    ContractCase(std::string caseId, const std::string_view caseWhat, Trigger trigger)
        : id(std::move(caseId)), what(caseWhat), run(Adapt(std::move(trigger)))
    {
    }

private:
    template <class Trigger>
    [[nodiscard]] static std::function<int()> Adapt(Trigger trigger)
    {
        if constexpr (std::is_void_v<std::invoke_result_t<const Trigger &>>)
        {
            // Called through std::function so that a trigger that always ends the process is not flagged as leaving code after it.
            return [fn = std::function<void()>(std::move(trigger))]() -> int {
                fn();
                return 0;
            };
        }
        else
        {
            return trigger;
        }
    }
};

// Every table of cases this executable can run. Each test executable defines it once, in its main file.
[[nodiscard]] std::span<const std::span<const ContractCase>> ContractTables();

// The child side ("--contract <id>"): runs the case `id` and returns its result, or 0 for an id that names no case
// ("none" breaks nothing).
int RunContractCase(std::string_view id);

// The parent side: runs the case `id` in a child of this executable. True when the child ended through FailContract
// (exit code 3) with its report; the reason is printed when not.
[[nodiscard]] bool BreaksContract(std::string_view id);

// The parent side for a whole table: every case breaks its contract, and a child that names no case ends cleanly and
// reports nothing. Prints the summary line "<family>: ..." when all pass.
[[nodiscard]] bool BreaksEveryContract(std::span<const ContractCase> cases, std::string_view family);

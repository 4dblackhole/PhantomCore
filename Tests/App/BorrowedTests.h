#pragma once

#include <string_view>

// Borrowed<T> and BorrowAnchor: counts after borrows, copies, conversions, assignment and reset, two threads, many
// targets, the layout without borrow checks, and (in child processes) each lifetime violation the checks stop.
int TestBorrowed();
// One violation, run by TestBorrowed in a child process; it ends the process in checked builds.
int RunBorrowViolation(std::string_view kind);

#include "System/Borrowed.h"

// Without borrow checks there is nothing to define; the header's detect_mismatch still marks the library.
#if PHANTOMCORE_CHECK_BORROWS

#include "System/CrashDump.h"

#include <Windows.h>

#include <cstdio>
#include <exception>
#include <format>
#include <string>

namespace PhantomCore
{
namespace borrow_detail
{
void FailBorrowCheck(const std::string_view report) noexcept
{
    const std::string line = std::string(report) + '\n';
    static_cast<void>(std::fwrite(line.data(), 1, line.size(), stderr));
    static_cast<void>(std::fflush(stderr));
    OutputDebugStringA(line.c_str());
    // A tester's run has no console or debugger: the crash dump and the game's log keep the report instead.
    NoteCrashCause(report);
    std::terminate();
}
} // namespace borrow_detail

BorrowAnchor::~BorrowAnchor()
{
    const std::scoped_lock hold(state_.lock);
    if (state_.first == nullptr)
        return;
    std::string report = "PhantomCore: ";
    state_.first->describe(*state_.first, report);
    report += std::format(" was destroyed while borrowed {} time(s):", state_.count);
    for (const borrow_detail::BorrowRecord* record = state_.first; record != nullptr; record = record->next)
    {
        report += std::format("\n  borrowed at {}({}) in {}", record->where.file_name(), record->where.line(),
                              record->where.function_name());
    }
    borrow_detail::FailBorrowCheck(report);
}

std::size_t BorrowAnchor::Count() const noexcept
{
    const std::scoped_lock hold(state_.lock);
    return state_.count;
}

void BorrowAnchor::Link(borrow_detail::BorrowRecord& record) const noexcept
{
    const std::scoped_lock hold(state_.lock);
    record.previous = nullptr;
    record.next = state_.first;
    if (state_.first != nullptr)
        state_.first->previous = &record;
    state_.first = &record;
    ++state_.count;
}

void BorrowAnchor::Unlink(borrow_detail::BorrowRecord& record) const noexcept
{
    const std::scoped_lock hold(state_.lock);
    if (record.previous != nullptr)
        record.previous->next = record.next;
    else
        state_.first = record.next;
    if (record.next != nullptr)
        record.next->previous = record.previous;
    record.previous = nullptr;
    record.next = nullptr;
    --state_.count;
}
} // namespace PhantomCore

#endif

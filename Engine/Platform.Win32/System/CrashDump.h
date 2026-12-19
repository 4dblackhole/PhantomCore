#pragma once

// Writes a minidump of this process when it crashes, and on request. The
// dump holds every thread's call stack and the loaded modules, not the heap,
// so it stays a few megabytes. It is written inside the process: no system
// setting is read or changed and nothing leaves the PC.

#include "System/Borrowed.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace PhantomCore
{
enum class CrashDumpReason : std::uint8_t
{
    UnhandledException, // access violation, stack overflow, uncaught SEH
    Terminate,          // std::terminate: an exception nobody caught, a noexcept that threw
    PureVirtualCall,
    InvalidParameter,   // the C runtime rejected an argument
    Requested,          // WriteNow
};

// What the service did. dumpPath stays valid while the service lives.
struct CrashDumpReport
{
    CrashDumpReason reason{};
    // The structured exception's code. std::terminate and the C runtime
    // handlers raise none, and neither does WriteNow.
    std::optional<std::uint32_t> exceptionCode;
    // Where the exception was raised, or for those handlers where they were
    // called from. Empty for WriteNow.
    std::optional<std::uint64_t> exceptionAddress;
    // The thread that crashed or asked.
    std::uint32_t threadId{};
    bool dumpWritten{};
    std::wstring_view dumpPath; // Into the service's own buffer.
    // What the code that ended the process said about it (NoteCrashCause): empty when nothing was noted, and for
    // WriteNow. Valid while the service lives; may hold several lines.
    std::string_view cause;
};

// The most bytes of a noted cause that a dump and its report keep; the rest is cut.
inline constexpr std::size_t CrashCauseCapacity = 4096;

// Leaves a text that explains the crash about to happen, such as a broken borrow, for the dump service: the next
// crash dump carries it as a comment stream and the observer gets it as CrashDumpReport::cause. Call it right before
// ending the process (std::terminate). The first text noted stays; later ones are ignored. Without a service it
// does nothing. Any thread; it does not allocate.
void NoteCrashCause(std::string_view text) noexcept;

// Told after each dump attempt, on the service's own thread. After a crash the
// process is damaged and about to end: use handles opened beforehand and
// fixed buffers, do not allocate, do not take locks other threads may hold.
class ICrashDumpObserver
{
public:
    virtual void OnCrashDump(const CrashDumpReport& report) noexcept = 0;

protected:
    ~ICrashDumpObserver() = default;
};

// While one exists, a crash of this process leaves
// <directory>/<filePrefix>-YYYYMMDD-HHMMSS-<reason>.dmp before Windows ends the
// process as it always did. Only one service can exist at a time.
//
// The crashing thread only hands over to a thread the service started
// beforehand, so a stack overflow or a crash inside a lock can still be
// written. The library that writes dumps is loaded by Start.
class CrashDumpService final
{
    struct ConstructionKey
    {
        explicit ConstructionKey() = default;
    };

public:
    // Creates the directory when it is missing, deletes the oldest dumps of
    // this prefix beyond keepNewest and starts the service. A directory or
    // dump library that cannot be used is expected (a read-only folder, a
    // stripped system): the reason is returned instead and nothing is
    // installed, so the caller can run on without dumps. A service that
    // already exists is a broken contract (FailContract). observer may be null
    // and must outlive the service. The service stays where it is made
    // (it cannot move): keep the returned variant itself.
    [[nodiscard]] static std::variant<CrashDumpService, std::string> Start(
        const std::filesystem::path& directory,
        std::wstring_view filePrefix,
        std::uint32_t keepNewest,
        ICrashDumpObserver* observer);
    // Only Start makes a service, once the writer is ready; this installs the handlers.
    explicit CrashDumpService(ConstructionKey) noexcept;
    ~CrashDumpService();

    CrashDumpService(const CrashDumpService&) = delete;
    CrashDumpService& operator=(const CrashDumpService&) = delete;

    // Writes a dump of the process as it is now, from any thread, and keeps
    // running: for a stalled main loop, where the stacks say where it waits.
    // suffix names the file (ASCII letters, digits and '-'); it replaces
    // "requested" in the file name. False when the dump could not be written.
    [[nodiscard]] bool WriteNow(std::string_view suffix = {}) noexcept;
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

private:
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

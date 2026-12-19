#include "System/CrashDump.h"
#include "Contract/ContractFailure.h"

#include <Windows.h>
#include <DbgHelp.h>
#include <intrin.h>
#include <strsafe.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace PhantomCore
{
namespace
{
    // dbghelp.dll is loaded by name at start, so a Client needs no import
    // library and the crash path needs no loader.
    using WriteDumpFunction = BOOL(WINAPI*)(
        HANDLE,
        DWORD,
        HANDLE,
        MINIDUMP_TYPE,
        PMINIDUMP_EXCEPTION_INFORMATION,
        PMINIDUMP_USER_STREAM_INFORMATION,
        PMINIDUMP_CALLBACK_INFORMATION);

    constexpr std::size_t PathCapacity = 1024;
    constexpr std::size_t SuffixCapacity = 32;
    // How long a crashing thread waits for the dump before it lets the
    // process end anyway.
    constexpr DWORD DumpWaitMilliseconds = 20000;
    // Stack kept back for the handlers after a stack overflow on the thread
    // that created the service.
    constexpr ULONG GuaranteedStackBytes = 64 * 1024;
    // A C++ exception has its own code; std::terminate and the C runtime
    // handlers have none, so their dumps carry this one.
    constexpr DWORD NoExceptionCode = 0xE0504843;

    struct HandleCloser
    {
        void operator()(const HANDLE handle) const noexcept
        {
            CloseHandle(handle);
        }
    };
    struct LibraryFreer
    {
        void operator()(const HMODULE library) const noexcept
        {
            FreeLibrary(library);
        }
    };
    using UniqueHandle = std::unique_ptr<std::remove_pointer_t<HANDLE>, HandleCloser>;
    using UniqueLibrary = std::unique_ptr<std::remove_pointer_t<HMODULE>, LibraryFreer>;

    // What a service opens. ReleaseState closes them, from the service destructor or a Start that did not finish.
    struct OpenedHandles
    {
        UniqueLibrary library;
        UniqueHandle requestEvent;
        UniqueHandle doneEvent;
        UniqueHandle stopEvent;
        UniqueHandle thread;
    };

    // Holds a value that static destruction leaves alone. A service that is never destroyed (the process
    // called exit while it lived) keeps its handlers installed, and they need open handles to the end.
    template <typename T>
    union NeverDestroyed
    {
        NeverDestroyed() noexcept : value()
        {
        }
        ~NeverDestroyed()
        {
        }
        NeverDestroyed(const NeverDestroyed&) = delete;
        NeverDestroyed& operator=(const NeverDestroyed&) = delete;

        T value;
    };

    // Everything a crash touches lives here, sized beforehand: the crash path
    // allocates nothing. One service exists at a time, so one state does.
    struct State
    {
        WriteDumpFunction write{};
        ICrashDumpObserver* observer{}; // Not owned: Start's caller keeps it alive while the service lives.
        NeverDestroyed<OpenedHandles> opened;
        DWORD writerThreadId{};
        wchar_t directoryAndPrefix[PathCapacity]{};
        wchar_t dumpPath[PathCapacity]{};

        // One request at a time: the thread that sets busy fills these.
        std::atomic<bool> busy{};
        CrashDumpReason reason{};
        EXCEPTION_POINTERS* exception{}; // The crashing thread's record, valid while that thread waits for the writer.
        DWORD threadId{};
        char suffix[SuffixCapacity]{};
        bool written{};

        // NoteCrashCause: the thread that sets causeTaken fills the text, then sets causeReady.
        std::atomic<bool> causeTaken{};
        std::atomic<bool> causeReady{};
        char cause[CrashCauseCapacity]{};
        std::size_t causeLength{};

        LPTOP_LEVEL_EXCEPTION_FILTER previousFilter{};
        std::terminate_handler previousTerminate{};
        _purecall_handler previousPureCall{};
        _invalid_parameter_handler previousInvalidParameter{};

        // Normal-context only (construction and after a requested dump).
        std::filesystem::path directory;
        std::wstring prefix;
        std::uint32_t keepNewest{};

        // Whether a service exists (one at a time).
        std::atomic<bool> installed{};
        // SubmitHere: the context and record of a crash that came without an exception. The first thread to set
        // submitted fills them; another waits while the first ends the process.
        std::atomic<bool> submitted{};
        CONTEXT submittedContext{};
        EXCEPTION_RECORD submittedRecord{};
    };

    // The crash handlers (SEH filter, terminate, pure call, invalid parameter) are process-wide entry points that
    // get no object. One service exists at a time, so this is its one state, reachable from anywhere as a crash dump
    // of the C runtime is (user decision on crash reporting).
    // style-allow(global-mutable): the crash handlers' one state, as said above.
    State state;

    // The file name suffix of each reason (string literals).
    constexpr std::array<std::pair<CrashDumpReason, const char*>, 5> ReasonSuffixes{{
        {CrashDumpReason::UnhandledException, "crash"},
        {CrashDumpReason::Terminate, "terminate"},
        {CrashDumpReason::PureVirtualCall, "purecall"},
        {CrashDumpReason::InvalidParameter, "invalid-parameter"},
        {CrashDumpReason::Requested, "requested"},
    }};

    [[nodiscard]] const char* DefaultSuffix(const CrashDumpReason reason) noexcept
    {
        const auto entry = std::ranges::find(ReasonSuffixes, reason, &std::pair<CrashDumpReason, const char*>::first);
        return entry != ReasonSuffixes.end() ? entry->second : "dump";
    }

    // The writer and the observer are foreign code running in a damaged
    // process. A second fault inside them must not take the first dump along.
    [[nodiscard]] bool CallWriter(const HANDLE file,
                                  MINIDUMP_EXCEPTION_INFORMATION* exception,
                                  MINIDUMP_USER_STREAM_INFORMATION* streams) noexcept
    {
        __try
        {
            const auto type = static_cast<MINIDUMP_TYPE>(
                MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
            return state.write(
                       GetCurrentProcess(), GetCurrentProcessId(), file, type, exception, streams, nullptr) != FALSE;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    void CallObserver(const CrashDumpReport& report) noexcept
    {
        __try
        {
            state.observer->OnCrashDump(report);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }

    // The noted cause, for a crash (not for WriteNow); null when there is none.
    [[nodiscard]] const char* NotedCause() noexcept
    {
        if (state.reason == CrashDumpReason::Requested)
            return nullptr;
        return state.causeReady.load(std::memory_order_acquire) ? state.cause : nullptr;
    }

    // Runs on the writer thread for the request the busy thread left in state.
    void WriteRequestedDump() noexcept
    {
        const char* const cause = NotedCause();
        SYSTEMTIME now{};
        GetLocalTime(&now);
        const char* suffix = state.suffix[0] != 0 ? state.suffix : DefaultSuffix(state.reason);
        state.written = false;
        const HRESULT named = StringCchPrintfW(
            state.dumpPath,
            PathCapacity,
            L"%s-%04u%02u%02u-%02u%02u%02u-%hs.dmp",
            state.directoryAndPrefix,
            now.wYear,
            now.wMonth,
            now.wDay,
            now.wHour,
            now.wMinute,
            now.wSecond,
            suffix);
        if (SUCCEEDED(named))
        {
            const HANDLE file = CreateFileW(
                state.dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE)
            {
                MINIDUMP_EXCEPTION_INFORMATION exception{state.threadId, state.exception, FALSE};
                // The cause rides along as the dump's comment, which debuggers show when they open it.
                MINIDUMP_USER_STREAM comment{CommentStreamA, static_cast<ULONG>(state.causeLength + 1), state.cause};
                MINIDUMP_USER_STREAM_INFORMATION streams{1, &comment};
                state.written = CallWriter(file, state.exception != nullptr ? &exception : nullptr,
                                           cause != nullptr ? &streams : nullptr);
                CloseHandle(file);
                // A file that holds no dump would only mislead.
                if (!state.written)
                    DeleteFileW(state.dumpPath);
            }
        }

        if (state.observer == nullptr)
            return;
        CrashDumpReport report;
        report.reason = state.reason;
        if (state.exception != nullptr && state.exception->ExceptionRecord != nullptr)
        {
            const EXCEPTION_RECORD& record = *state.exception->ExceptionRecord;
            if (record.ExceptionCode != NoExceptionCode)
                report.exceptionCode = record.ExceptionCode;
            report.exceptionAddress = reinterpret_cast<std::uint64_t>(record.ExceptionAddress);
        }
        report.threadId = state.threadId;
        report.dumpWritten = state.written;
        report.dumpPath = std::wstring_view(state.dumpPath);
        if (cause != nullptr)
            report.cause = std::string_view(cause, state.causeLength);
        CallObserver(report);
    }

    DWORD WINAPI WriterThread(void*) noexcept
    {
        const OpenedHandles& opened = state.opened.value;
        const HANDLE events[]{opened.stopEvent.get(), opened.requestEvent.get()};
        while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
        {
            WriteRequestedDump();
            SetEvent(opened.doneEvent.get());
        }
        return 0;
    }

    // Hands the request to the writer thread and waits for it. Callable from a
    // crashing thread: no allocation, no lock, almost no stack.
    bool Submit(const CrashDumpReason reason, EXCEPTION_POINTERS* exception, const char* suffix) noexcept
    {
        // A fault on the writer thread itself cannot be written by it.
        if (!state.installed.load() || GetCurrentThreadId() == state.writerThreadId)
            return false;
        // Another thread is being written. Its dump shows this thread too, so
        // waiting is enough; a crash does not wait forever.
        DWORD waited = 0;
        while (state.busy.exchange(true))
        {
            if (waited >= DumpWaitMilliseconds)
                return false;
            Sleep(20);
            waited += 20;
        }
        state.reason = reason;
        state.exception = exception;
        state.threadId = GetCurrentThreadId();
        state.suffix[0] = 0;
        if (suffix != nullptr)
            static_cast<void>(StringCchCopyA(state.suffix, SuffixCapacity, suffix));
        const OpenedHandles& opened = state.opened.value;
        ResetEvent(opened.doneEvent.get());
        SetEvent(opened.requestEvent.get());
        const bool finished = WaitForSingleObject(opened.doneEvent.get(), DumpWaitMilliseconds) == WAIT_OBJECT_0;
        const bool written = finished && state.written;
        // After a timeout the writer may still be using the request.
        if (finished)
            state.busy.store(false);
        return written;
    }

    // std::terminate and the C runtime handlers come without an exception.
    // The context captured here lets the dump open on the thread and frame
    // that asked.
    __declspec(noinline) void SubmitHere(const CrashDumpReason reason) noexcept
    {
        CONTEXT& context = state.submittedContext;
        EXCEPTION_RECORD& record = state.submittedRecord;
        if (state.submitted.exchange(true))
        {
            // A second thread arrives while the first is ending the process.
            Sleep(DumpWaitMilliseconds);
            return;
        }
        RtlCaptureContext(&context);
        record.ExceptionCode = NoExceptionCode;
        record.ExceptionAddress = _ReturnAddress();
        EXCEPTION_POINTERS pointers{&record, &context};
        static_cast<void>(Submit(reason, &pointers, nullptr));
    }

    LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* exception) noexcept
    {
        static_cast<void>(Submit(CrashDumpReason::UnhandledException, exception, nullptr));
        // Windows then ends the process the way it did before the service existed.
        return state.previousFilter != nullptr ? state.previousFilter(exception) : EXCEPTION_CONTINUE_SEARCH;
    }

    [[noreturn]] void OnTerminate() noexcept
    {
        SubmitHere(CrashDumpReason::Terminate);
        if (state.previousTerminate != nullptr)
            state.previousTerminate();
        std::abort();
    }

    void OnPureVirtualCall() noexcept
    {
        SubmitHere(CrashDumpReason::PureVirtualCall);
        if (state.previousPureCall != nullptr)
            state.previousPureCall();
        std::abort();
    }

    void OnInvalidParameter(
        const wchar_t* expression,
        const wchar_t* function,
        const wchar_t* file,
        const unsigned int line,
        const uintptr_t reserved) noexcept
    {
        SubmitHere(CrashDumpReason::InvalidParameter);
        if (state.previousInvalidParameter != nullptr)
            state.previousInvalidParameter(expression, function, file, line, reserved);
        // Without a handler the runtime ends the process here; so does this.
        std::abort();
    }

    // The newest keepNewest dumps of this prefix stay. Names carry their time,
    // so name order is age order.
    void RemoveOldDumps() noexcept
    {
        try
        {
            std::vector<std::filesystem::path> dumps;
            std::error_code error;
            for (std::filesystem::directory_iterator entry(state.directory, error), end; !error && entry != end;
                 entry.increment(error))
            {
                const std::wstring name = entry->path().filename().wstring();
                const bool ours = name.starts_with(state.prefix + L"-") && entry->path().extension() == L".dmp";
                if (ours)
                    dumps.push_back(entry->path());
            }
            std::sort(dumps.begin(), dumps.end());
            const std::size_t keep = state.keepNewest;
            for (std::size_t index = 0; index + keep < dumps.size(); ++index)
                std::filesystem::remove(dumps[index], error);
        }
        catch (...) // style-allow(catch): no memory to list old dumps only leaves them; the service still starts.
        {
        }
    }

    [[nodiscard]] bool ValidSuffix(const std::string_view suffix) noexcept
    {
        if (suffix.size() >= SuffixCapacity)
            return false;
        return std::all_of(suffix.begin(), suffix.end(), [](const char character) {
            const bool lower = character >= 'a' && character <= 'z';
            const bool upper = character >= 'A' && character <= 'Z';
            const bool digit = character >= '0' && character <= '9';
            return lower || upper || digit || character == '-';
        });
    }

    void ReleaseState() noexcept
    {
        OpenedHandles& opened = state.opened.value;
        opened.thread.reset();
        opened.requestEvent.reset();
        opened.doneEvent.reset();
        opened.stopEvent.reset();
        opened.library.reset();
        state.write = nullptr;
        state.observer = nullptr;
        state.writerThreadId = 0;
        state.busy.store(false);
        state.causeReady.store(false);
        state.causeLength = 0;
        state.causeTaken.store(false);
        state.installed.store(false);
    }

    // The reason the dump library or the writer thread cannot be used, or nothing when both are ready.
    [[nodiscard]] std::optional<std::string> PrepareWriter()
    {
        OpenedHandles& opened = state.opened.value;
        // The system copy only: a crash handler must not load a planted DLL.
        opened.library.reset(LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
        if (opened.library != nullptr)
            state.write =
                reinterpret_cast<WriteDumpFunction>(GetProcAddress(opened.library.get(), "MiniDumpWriteDump"));
        if (state.write == nullptr)
            return "The crash dump library (dbghelp.dll) cannot be used.";

        // The writer thread waits on these from its start, so they exist first.
        opened.requestEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        opened.doneEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        opened.stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        const bool requestEvents = opened.requestEvent != nullptr && opened.doneEvent != nullptr;
        if (requestEvents && opened.stopEvent != nullptr)
            opened.thread.reset(CreateThread(nullptr, 0, WriterThread, nullptr, 0, &state.writerThreadId));
        if (opened.thread == nullptr)
            return "The crash dump writer thread could not be started.";
        return std::nullopt;
    }

    // Fills the state for a new service. The reason the directory or the dump library cannot be used is returned:
    // a locked-down PC is expected, and the program runs on without dumps.
    [[nodiscard]] std::optional<std::string> PrepareState(const std::filesystem::path& directory,
                                                          const std::wstring_view filePrefix,
                                                          const std::uint32_t keepNewest,
                                                          ICrashDumpObserver* const observer)
    {
        std::error_code created;
        std::filesystem::create_directories(directory, created);
        if (created)
            return std::filesystem::filesystem_error("create_directories", directory, created).what();
        const std::wstring base = (directory / filePrefix).wstring();
        if (filePrefix.empty() || FAILED(StringCchCopyW(state.directoryAndPrefix, PathCapacity - 64, base.c_str())))
            return "The crash dump path is empty or too long.";
        state.directory = directory;
        state.prefix = filePrefix;
        state.keepNewest = keepNewest;
        state.observer = observer;
        RemoveOldDumps();
        return PrepareWriter();
    }

    // Leaves nothing installed when Start does not finish: the state or the writer cannot be used, or memory ran
    // out while the state was half filled.
    class StartRollback final
    {
    public:
        StartRollback() noexcept = default;
        ~StartRollback()
        {
            if (!kept_)
                ReleaseState();
        }
        StartRollback(const StartRollback&) = delete;
        StartRollback& operator=(const StartRollback&) = delete;

        void Keep() noexcept
        {
            kept_ = true;
        }

    private:
        bool kept_{};
    };
}

std::variant<CrashDumpService, std::string> CrashDumpService::Start(
    const std::filesystem::path& directory,
    const std::wstring_view filePrefix,
    const std::uint32_t keepNewest,
    ICrashDumpObserver* observer)
{
    using Started = std::variant<CrashDumpService, std::string>;
    if (state.installed.exchange(true))
        FailContract("A CrashDumpService already exists in this process.");
    StartRollback rollback;
    if (std::optional<std::string> failure = PrepareState(directory, filePrefix, keepNewest, observer))
        return Started(std::in_place_type<std::string>, std::move(*failure));
    rollback.Keep();
    return Started(std::in_place_type<CrashDumpService>, ConstructionKey{});
}

CrashDumpService::CrashDumpService(ConstructionKey) noexcept
{
    ULONG guaranteed = GuaranteedStackBytes;
    static_cast<void>(SetThreadStackGuarantee(&guaranteed));
    state.previousFilter = SetUnhandledExceptionFilter(OnUnhandledException);
    state.previousTerminate = std::set_terminate(OnTerminate);
    state.previousPureCall = _set_purecall_handler(OnPureVirtualCall);
    state.previousInvalidParameter = _set_invalid_parameter_handler(OnInvalidParameter);
}

CrashDumpService::~CrashDumpService()
{
    SetUnhandledExceptionFilter(state.previousFilter);
    std::set_terminate(state.previousTerminate);
    _set_purecall_handler(state.previousPureCall);
    _set_invalid_parameter_handler(state.previousInvalidParameter);
    SetEvent(state.opened.value.stopEvent.get());
    WaitForSingleObject(state.opened.value.thread.get(), INFINITE);
    ReleaseState();
}

bool CrashDumpService::WriteNow(const std::string_view suffix) noexcept
{
    if (!ValidSuffix(suffix))
        return false;
    char name[SuffixCapacity]{};
    std::copy(suffix.begin(), suffix.end(), name);
    const bool written = Submit(CrashDumpReason::Requested, nullptr, suffix.empty() ? nullptr : name);
    // The process goes on after a requested dump, so the limit is kept here too.
    RemoveOldDumps();
    return written;
}

void NoteCrashCause(const std::string_view text) noexcept
{
    if (!state.installed.load() || state.causeTaken.exchange(true))
        return;
    const std::size_t length = std::min(text.size(), CrashCauseCapacity - 1);
    std::copy_n(text.data(), length, state.cause);
    state.cause[length] = '\0';
    state.causeLength = length;
    state.causeReady.store(true, std::memory_order_release);
}

} // namespace PhantomCore

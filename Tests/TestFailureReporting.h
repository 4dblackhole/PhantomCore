#pragma once

#include <Windows.h>
#include <crtdbg.h>

#include <cstdlib>

// A failing test reports on stderr and through its exit code; it never waits on a window. Without this a Debug CRT
// assertion (an STL range check) or abort() opens a modal box and the run stops until someone closes it.
inline void ReportTestFailuresWithoutWindows() noexcept
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    // Debug builds only; the macros are empty in Release.
    static_cast<void>(_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE));
    static_cast<void>(_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR));
    static_cast<void>(_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE));
    static_cast<void>(_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR));
}

#include "Win32ResourceTests.h"
#include "PhantomCore.h"

#include <Windows.h>
#include <objbase.h>

#include <iostream>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    int failureCount = 0;
    constexpr int StressHandles = 10'000;
    constexpr int StressApartments = 1'000;
    // Handles the process may open meanwhile on its own; a leak of the stress would be thousands.
    constexpr DWORD HandleNoise = 16;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    // Whether handle still names an open object of this process.
    bool IsOpen(const HANDLE handle)
    {
        DWORD flags = 0;
        return GetHandleInformation(handle, &flags) != FALSE;
    }

    HANDLE NewEvent()
    {
        return CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }

    DWORD HandleCount()
    {
        DWORD count = 0;
        static_cast<void>(GetProcessHandleCount(GetCurrentProcess(), &count));
        return count;
    }

    void TestUniqueHandleOwnership()
    {
        const HANDLE raw = NewEvent();
        Check(raw != nullptr, "The test event is created.");
        UniqueHandle second;
        {
            UniqueHandle first(raw);
            Check(static_cast<bool>(first) && first.Get() == raw, "A handle holds what it was given.");
            second = std::move(first);
        }
        // The source went out of scope after the move: it closed nothing.
        Check(second.Get() == raw && IsOpen(raw), "A move hands the handle over; the source does not close it.");

        UniqueHandle third(NewEvent());
        const HANDLE replaced = third.Get();
        third = std::move(second);
        Check(third.Get() == raw && !IsOpen(replaced), "Move assignment closes the handle it replaces.");

        third.Reset();
        Check(!third && !IsOpen(raw), "Reset closes the handle once and holds none.");
        third.Reset();
        Check(!third, "A second Reset has nothing to close.");
    }

    void TestUniqueHandleNoHandle()
    {
        // CreateFile reports a failure with INVALID_HANDLE_VALUE, CreateEvent with nullptr: neither is a handle.
        const UniqueHandle failedFile(INVALID_HANDLE_VALUE);
        Check(!failedFile && failedFile.Get() == nullptr, "INVALID_HANDLE_VALUE holds no handle.");
        UniqueHandle reset(NewEvent());
        reset.Reset(INVALID_HANDLE_VALUE);
        Check(!reset && reset.Get() == nullptr, "Reset to INVALID_HANDLE_VALUE holds no handle.");
        const UniqueHandle none;
        Check(!none && none.Get() == nullptr, "A default handle holds none.");

        const HANDLE file = CreateFileW(L"\\\\?\\Z:\\no-such-folder\\no-such-file", GENERIC_READ, 0, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const UniqueHandle missing(file);
        Check(!missing, "A failed CreateFile gives an empty handle.");
    }

    void TestUniqueHandleStress()
    {
        // Many handles made, moved and dropped: the process ends with as many handles as it began with.
        const DWORD before = HandleCount();
        std::vector<UniqueHandle> handles;
        handles.reserve(StressHandles / 10);
        for (int index = 0; index < StressHandles; ++index)
        {
            UniqueHandle made(NewEvent());
            if (index % 10 == 0)
                handles.push_back(std::move(made));
            else if (!handles.empty())
                handles.back() = std::move(made);
        }
        Check(HandleCount() >= before + handles.size(), "The kept handles stay open.");
        handles.clear();
        Check(HandleCount() <= before + HandleNoise, "Every handle made is closed once.");
    }

    // Runs body on a new thread (each COM test needs its own apartment state).
    template <class Body> void OnThread(Body body)
    {
        std::thread(std::move(body)).join();
    }

    void TestComApartment()
    {
        OnThread([] {
            {
                const auto outer = ComApartment::TryEnter(COINIT_APARTMENTTHREADED);
                Check(outer.Result() == S_OK, "A fresh thread enters a single-threaded apartment.");
                const auto inner = ComApartment::TryEnter(COINIT_APARTMENTTHREADED);
                Check(inner.Result() == S_FALSE, "Entering the same apartment again counts one more entry.");
            }
            // Both entries were undone: the thread may now choose the other model.
            const HRESULT multi = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            Check(multi == S_OK, "Leaving every entry leaves the thread without an apartment.");
            if (SUCCEEDED(multi))
                CoUninitialize();
        });

        OnThread([] {
            const HRESULT multi = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            {
                const auto other = ComApartment::TryEnter(COINIT_APARTMENTTHREADED);
                Check(other.Result() == RPC_E_CHANGED_MODE, "A thread of the other model keeps it, without a throw.");
            }
            // Nothing was undone for the failed entry: the thread is still in its multithreaded apartment.
            const HRESULT again = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            Check(again == S_FALSE, "A failed entry undoes nothing.");
            if (SUCCEEDED(again))
                CoUninitialize();
            if (SUCCEEDED(multi))
                CoUninitialize();
        });

        OnThread([] {
            for (int round = 0; round < StressApartments; ++round)
            {
                const auto apartment = ComApartment::TryEnter(COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                if (apartment.Result() != S_OK)
                {
                    Check(false, "Every round enters a fresh apartment.");
                    break;
                }
            }
        });
    }
} // namespace

int TestWin32Resources()
{
    failureCount = 0;
    TestUniqueHandleOwnership();
    TestUniqueHandleNoHandle();
    TestUniqueHandleStress();
    TestComApartment();
    if (failureCount == 0)
        std::cout << "Win32 resource tests passed.\n";
    return failureCount;
}

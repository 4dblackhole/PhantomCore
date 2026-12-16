#pragma once

namespace PhantomCore
{
// RAII wrapper for one COM apartment on the calling thread: CoUninitialize at the end matches a CoInitializeEx that
// succeeded (S_OK or S_FALSE), and nothing is undone for one that failed. The public header does not include
// Windows.h: the model is the COINIT flags as a DWORD (unsigned long) and the result an HRESULT (long).
class ComApartment final
{
public:
    // Require every call site to choose an apartment deliberately. Some
    // COM-backed APIs, including FMOD ASIO enumeration, require an STA.
    // Throws when the thread cannot enter it (the engine's start, which reports the failure); a thread already in
    // another model is a broken contract (FailContract).
    explicit ComApartment(unsigned long concurrencyModel);
    // Enters the apartment without throwing, for code that works on (a file dialog, the shell) or reports the failure
    // itself. A thread that already has another model keeps it (Result() is RPC_E_CHANGED_MODE).
    [[nodiscard]] static ComApartment TryEnter(unsigned long concurrencyModel) noexcept;
    ~ComApartment();

    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;

    // The CoInitializeEx result: S_OK or S_FALSE when the thread entered the apartment, a failure code when it did not.
    [[nodiscard]] long Result() const noexcept { return result_; }

private:
    struct NoThrow
    {
    };
    ComApartment(NoThrow, unsigned long concurrencyModel) noexcept;

    long result_{};
};

} // namespace PhantomCore

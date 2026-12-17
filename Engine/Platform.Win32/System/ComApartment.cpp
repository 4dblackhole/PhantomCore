#include "System/ComApartment.h"
#include "Contract/ContractFailure.h"

#include <Windows.h>
#include <objbase.h>

#include <stdexcept>
#include <type_traits>


namespace PhantomCore
{
static_assert(std::is_same_v<DWORD, unsigned long> && std::is_same_v<HRESULT, long>,
              "ComApartment keeps the COINIT model and the HRESULT without Windows.h");

ComApartment::ComApartment(const DWORD concurrencyModel)
{
    result_ = CoInitializeEx(nullptr, concurrencyModel);
    // The engine enters each of its threads in the model that thread needs: another model already set is a bug.
    if (result_ == RPC_E_CHANGED_MODE)
        FailContract("The current thread already uses an incompatible COM apartment model.");
    if (FAILED(result_))
        // style-allow(throw): COM that cannot start (no memory) is a real error; the engine's start reports it.
        throw std::runtime_error("CoInitializeEx failed.");
}

ComApartment ComApartment::TryEnter(const DWORD concurrencyModel) noexcept
{
    return ComApartment(NoThrow{}, concurrencyModel);
}

ComApartment::ComApartment(NoThrow, const DWORD concurrencyModel) noexcept
    : result_(CoInitializeEx(nullptr, concurrencyModel))
{
}

ComApartment::~ComApartment()
{
    if (SUCCEEDED(result_))
    {
        CoUninitialize();
    }
}

} // namespace PhantomCore

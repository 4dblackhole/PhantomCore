#include "System/ComApartment.h"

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
    if (result_ == RPC_E_CHANGED_MODE)
    {
        throw std::runtime_error(
            "The current thread already uses an incompatible COM apartment model.");
    }
    if (FAILED(result_))
    {
        throw std::runtime_error("CoInitializeEx failed.");
    }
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

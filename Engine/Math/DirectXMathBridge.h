#pragma once

// Backend-only conversion. Public storage never aliases DirectX objects.
#include "Math.h"
#include <DirectXMath.h>
#include <bit>

// LoadFloatN reads a value and StoreFloatN returns one. The forms that take a pointer follow DirectXMath's
// shape; they stay for the callers that still use them and do the same conversion.
namespace PhantomCore::NativeMath
{
static_assert(sizeof(Float2) == sizeof(DirectX::XMFLOAT2));
static_assert(alignof(Float2) == alignof(DirectX::XMFLOAT2));
[[nodiscard]] inline DirectX::XMFLOAT2 ToNative(const Float2& value) noexcept
{ return std::bit_cast<DirectX::XMFLOAT2>(value); }
[[nodiscard]] inline DirectX::XMVECTOR LoadFloat2(const Float2& value) noexcept
{
    const auto native = ToNative(value);
    return DirectX::XMLoadFloat2(&native);
}
[[nodiscard]] inline Float2 StoreFloat2(DirectX::FXMVECTOR value) noexcept
{
    DirectX::XMFLOAT2 native;
    DirectX::XMStoreFloat2(&native, value);
    return std::bit_cast<Float2>(native);
}
[[nodiscard]] inline DirectX::XMVECTOR LoadFloat2(const Float2* value) noexcept
{ return LoadFloat2(*value); }
inline void StoreFloat2(Float2* destination, DirectX::FXMVECTOR value) noexcept
{ *destination = StoreFloat2(value); }
static_assert(sizeof(Float3) == sizeof(DirectX::XMFLOAT3));
static_assert(alignof(Float3) == alignof(DirectX::XMFLOAT3));
[[nodiscard]] inline DirectX::XMFLOAT3 ToNative(const Float3& value) noexcept
{ return std::bit_cast<DirectX::XMFLOAT3>(value); }
[[nodiscard]] inline DirectX::XMVECTOR LoadFloat3(const Float3& value) noexcept
{
    const auto native = ToNative(value);
    return DirectX::XMLoadFloat3(&native);
}
[[nodiscard]] inline Float3 StoreFloat3(DirectX::FXMVECTOR value) noexcept
{
    DirectX::XMFLOAT3 native;
    DirectX::XMStoreFloat3(&native, value);
    return std::bit_cast<Float3>(native);
}
[[nodiscard]] inline DirectX::XMVECTOR LoadFloat3(const Float3* value) noexcept
{ return LoadFloat3(*value); }
inline void StoreFloat3(Float3* destination, DirectX::FXMVECTOR value) noexcept
{ *destination = StoreFloat3(value); }
static_assert(sizeof(Float4) == sizeof(DirectX::XMFLOAT4));
static_assert(alignof(Float4) == alignof(DirectX::XMFLOAT4));
[[nodiscard]] inline DirectX::XMFLOAT4 ToNative(const Float4& value) noexcept
{ return std::bit_cast<DirectX::XMFLOAT4>(value); }
[[nodiscard]] inline DirectX::XMVECTOR LoadFloat4(const Float4& value) noexcept
{
    const auto native = ToNative(value);
    return DirectX::XMLoadFloat4(&native);
}
[[nodiscard]] inline Float4 StoreFloat4(DirectX::FXMVECTOR value) noexcept
{
    DirectX::XMFLOAT4 native;
    DirectX::XMStoreFloat4(&native, value);
    return std::bit_cast<Float4>(native);
}
[[nodiscard]] inline DirectX::XMVECTOR LoadFloat4(const Float4* value) noexcept
{ return LoadFloat4(*value); }
inline void StoreFloat4(Float4* destination, DirectX::FXMVECTOR value) noexcept
{ *destination = StoreFloat4(value); }
static_assert(sizeof(Float4x4) == sizeof(DirectX::XMFLOAT4X4));
static_assert(alignof(Float4x4) == alignof(DirectX::XMFLOAT4X4));
[[nodiscard]] inline DirectX::XMFLOAT4X4 ToNative(const Float4x4& value) noexcept
{ return std::bit_cast<DirectX::XMFLOAT4X4>(value); }
[[nodiscard]] inline DirectX::XMMATRIX LoadFloat4x4(const Float4x4& value) noexcept
{
    const auto native = ToNative(value);
    return DirectX::XMLoadFloat4x4(&native);
}
[[nodiscard]] inline Float4x4 StoreFloat4x4(DirectX::FXMMATRIX value) noexcept
{
    DirectX::XMFLOAT4X4 native;
    DirectX::XMStoreFloat4x4(&native, value);
    return std::bit_cast<Float4x4>(native);
}
[[nodiscard]] inline DirectX::XMMATRIX LoadFloat4x4(const Float4x4* value) noexcept
{ return LoadFloat4x4(*value); }
inline void StoreFloat4x4(Float4x4* destination, DirectX::FXMMATRIX value) noexcept
{ *destination = StoreFloat4x4(value); }
} // namespace PhantomCore::NativeMath

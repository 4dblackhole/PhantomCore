#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <stdexcept>
#include <string>

namespace PhantomCore
{
namespace D3D12Detail
{
    // Linear buffers used for uploads, readback and per-frame instances.
    [[nodiscard]] inline D3D12_RESOURCE_DESC BufferDescription(
        const std::uint64_t byteCount) noexcept
    {
        D3D12_RESOURCE_DESC description{};
        description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        description.Width = byteCount;
        description.Height = 1;
        description.DepthOrArraySize = 1;
        description.MipLevels = 1;
        description.Format = DXGI_FORMAT_UNKNOWN;
        description.SampleDesc.Count = 1;
        description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        description.Flags = D3D12_RESOURCE_FLAG_NONE;
        return description;
    }

    // Names resources, heaps and allocators for validation messages, the
    // live-object report, DRED and graphics debuggers. Never fails a run.
    inline void SetDebugName(ID3D12Object& object, const wchar_t* name) noexcept
    {
        static_cast<void>(object.SetName(name));
    }

    // Serializes a version 1 root signature. A failure throws std::runtime_error with failurePrefix followed by
    // the serializer's diagnostics, or by noDiagnostics when it returned none.
    [[nodiscard]] inline Microsoft::WRL::ComPtr<ID3DBlob> SerializeRootSignature(
        const D3D12_ROOT_SIGNATURE_DESC& description, const char* const failurePrefix,
        const char* const noDiagnostics)
    {
        Microsoft::WRL::ComPtr<ID3DBlob> serialized;
        Microsoft::WRL::ComPtr<ID3DBlob> errors;
        const HRESULT result = D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1,
            serialized.ReleaseAndGetAddressOf(), errors.ReleaseAndGetAddressOf());
        if (SUCCEEDED(result))
            return serialized;
        const std::string details = errors != nullptr
            ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize())
            : std::string(noDiagnostics);
        // style-allow(throw): a built-in root signature that does not serialize is a real error, thrown by each caller before.
        throw std::runtime_error(failurePrefix + details);
    }
}

} // namespace PhantomCore

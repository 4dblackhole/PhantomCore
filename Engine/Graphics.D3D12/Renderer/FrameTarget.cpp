#include "Renderer/FrameTarget.h"

#include "Renderer/D3D12Error.h"
#include "Renderer/D3D12ResourceDescriptions.h"

#include <algorithm>
#include <iterator>

namespace PhantomCore
{
namespace D3D12Detail
{
namespace
{
    using Microsoft::WRL::ComPtr;

    [[nodiscard]] D3D12_RESOURCE_DESC TargetDescription(
        const DXGI_FORMAT format, const WindowResolution size, const D3D12_RESOURCE_FLAGS flags) noexcept
    {
        D3D12_RESOURCE_DESC description{};
        description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        description.Width = size.width;
        description.Height = size.height;
        description.DepthOrArraySize = 1;
        description.MipLevels = 1;
        description.Format = format;
        description.SampleDesc.Count = 1;
        description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        description.Flags = flags;
        return description;
    }

    [[nodiscard]] ComPtr<ID3D12Resource> CreateTarget(ID3D12Device& device, const D3D12_RESOURCE_DESC& description,
        const D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE& clearValue, const char* const operation)
    {
        D3D12_HEAP_PROPERTIES heapProperties{};
        heapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;
        ComPtr<ID3D12Resource> resource;
        ThrowIfFailed(
            device.CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &description, state, &clearValue,
                IID_PPV_ARGS(resource.ReleaseAndGetAddressOf())),
            operation);
        return resource;
    }

    [[nodiscard]] ComPtr<ID3D12DescriptorHeap> CreateViewHeap(
        ID3D12Device& device, const D3D12_DESCRIPTOR_HEAP_TYPE type, const char* const operation)
    {
        D3D12_DESCRIPTOR_HEAP_DESC description{};
        description.Type = type;
        description.NumDescriptors = 1;
        ComPtr<ID3D12DescriptorHeap> heap;
        ThrowIfFailed(
            device.CreateDescriptorHeap(&description, IID_PPV_ARGS(heap.ReleaseAndGetAddressOf())), operation);
        return heap;
    }
}

Microsoft::WRL::ComPtr<ID3D12Resource> CreateDepthTexture(ID3D12Device& device, const DXGI_FORMAT format, const WindowResolution size,
    const D3D12_CPU_DESCRIPTOR_HANDLE view)
{
    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = format;
    clearValue.DepthStencil.Depth = 1.0F;
    ComPtr<ID3D12Resource> depth = CreateTarget(device,
        TargetDescription(format, size, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL), D3D12_RESOURCE_STATE_DEPTH_WRITE,
        clearValue, "Create depth-stencil resource");
    D3D12_DEPTH_STENCIL_VIEW_DESC description{};
    description.Format = format;
    description.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device.CreateDepthStencilView(depth.Get(), &description, view);
    return depth;
}

OffscreenTarget::OffscreenTarget(ID3D12Device& device, const DXGI_FORMAT colorFormat, const DXGI_FORMAT depthFormat,
    const WindowResolution size, const ClearColor& clearColor)
    : size_(size), colorView_(CreateViewHeap(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, "Create off-screen RTV heap")),
      depthView_(CreateViewHeap(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, "Create off-screen DSV heap"))
{
    const float color[]{clearColor.red, clearColor.green, clearColor.blue, clearColor.alpha};
    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = colorFormat;
    std::copy(std::begin(color), std::end(color), std::begin(clearValue.Color));
    color_ = CreateTarget(device, TargetDescription(colorFormat, size, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),
        D3D12_RESOURCE_STATE_RENDER_TARGET, clearValue, "Create off-screen colour target");
    device.CreateRenderTargetView(color_.Get(), nullptr, colorView_->GetCPUDescriptorHandleForHeapStart());
    depth_ = CreateDepthTexture(device, depthFormat, size, depthView_->GetCPUDescriptorHandleForHeapStart());
    SetDebugName(*color_.Get(), L"Off-screen colour");
    SetDebugName(*depth_.Get(), L"Off-screen depth stencil");
}

FrameTarget OffscreenTarget::Target() const noexcept
{
    return {color_.Get(), colorView_->GetCPUDescriptorHandleForHeapStart(),
            depthView_->GetCPUDescriptorHandleForHeapStart(), size_.width, size_.height, std::nullopt};
}
}

} // namespace PhantomCore

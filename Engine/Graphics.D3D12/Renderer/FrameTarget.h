#pragma once

#include "Rendering/RenderContext.h"
#include "Window/WindowControl.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <optional>

namespace PhantomCore
{
namespace D3D12Detail
{
    // What one frame draws into: a back buffer of the window or an off-screen target. The colour texture is in the
    // RENDER_TARGET state from the clear until the frame's last copy.
    struct FrameTarget
    {
        // Borrowed (a COM object): the swap chain's or the OffscreenTarget's, which outlives the open frame.
        ID3D12Resource* color{};
        D3D12_CPU_DESCRIPTOR_HANDLE renderTargetView{};
        D3D12_CPU_DESCRIPTOR_HANDLE depthStencilView{};
        std::uint32_t width{};
        std::uint32_t height{};
        // Empty for an off-screen target.
        std::optional<std::uint32_t> backBuffer;
    };

    // A depth texture for a frame target, with its view written to `view`. Throws when the GPU has no memory for it.
    [[nodiscard]] Microsoft::WRL::ComPtr<ID3D12Resource> CreateDepthTexture(
        ID3D12Device& device, DXGI_FORMAT format, WindowResolution size, D3D12_CPU_DESCRIPTOR_HANDLE view);

    // A colour and a depth texture of its own for frames that no window shows.
    class OffscreenTarget final
    {
    public:
        // Throws when the GPU has no memory for them. clearColor is the one its frames are usually cleared with.
        OffscreenTarget(ID3D12Device& device, DXGI_FORMAT colorFormat, DXGI_FORMAT depthFormat, WindowResolution size,
                        const ClearColor& clearColor);
        [[nodiscard]] WindowResolution Extent() const noexcept { return size_; }
        [[nodiscard]] FrameTarget Target() const noexcept;

    private:
        WindowResolution size_;
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> colorView_;
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> depthView_;
        Microsoft::WRL::ComPtr<ID3D12Resource> color_;
        Microsoft::WRL::ComPtr<ID3D12Resource> depth_;
    };
}

} // namespace PhantomCore

#pragma once

#include "Rendering/RenderContext.h"
#include "Renderer/FrameImageReadbackQueue.h"
#include "Renderer/GraphicsBindings.h"
#include "System/Borrowed.h"

#include <d3d12.h>

namespace PhantomCore
{
// Engine-owned recording state, borrowed for one BeginFrame/EndFrame pair.
struct RenderFrameContext final
{
    // Borrowed (a COM object): the renderer's frame command list.
    ID3D12GraphicsCommandList* commandList{};
    // The state recorded into commandList; passes that draw during the frame bind through it.
    Borrowed<D3D12Detail::GraphicsBindings> bindings;
    D3D12_VIEWPORT viewport{};
    D3D12_RECT scissorRectangle{};
    D3D12_CPU_DESCRIPTOR_HANDLE renderTargetView{};
    D3D12_CPU_DESCRIPTOR_HANDLE depthStencilView{};
    std::uint64_t renderIndex{};
    Borrowed<FrameImageReadbackQueue> imageReadbacks;

    // The frame ended, or the renderer releases what the borrows point at.
    void EndBorrows() noexcept
    {
        bindings.Reset();
        imageReadbacks.Reset();
    }

    void Attach(RenderContext& context) const noexcept
    {
        context.frame_ = this;
    }

    [[nodiscard]] static const RenderFrameContext* Find(
        const RenderContext& context) noexcept
    {
        const auto* frame = context.frame_;
        return frame != nullptr && frame->renderIndex == context.renderIndex
            ? frame : nullptr;
    }
};

} // namespace PhantomCore

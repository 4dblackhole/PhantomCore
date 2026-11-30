#pragma once

#include "Renderer/FrameDrawRecord.h"
#include "Renderer/GraphicsBindings.h"
#include "Text/TextRendering.h"
#include "Texture/TextureManager.h"
#include <d3d12.h>
#include <span>

// Keeps native initialization and recording outside the public text contract.
namespace PhantomCore
{
struct TextRenderingBackend final
{
    struct CanvasDraw
    {
        TextLayoutHandle layout;
        TextDrawCommand command;
    };

    // The atlas borrows descriptor blocks from textures, whose heap every pass binds; the caller keeps the
    // texture manager until it shuts this text system down.
    // frameDraws: the renderer's draw record (it outlives the text system), or null.
    static void Initialize(TextRenderSystem& text, ID3D12Device& device, TextureManager& textures,
        D3D12Detail::FrameDrawRecorder* frameDraws, DXGI_FORMAT color, DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN);
    static void Shutdown(TextRenderSystem& text) noexcept;
    // A render index can contain multiple off-screen passes. All of them
    // append to the same fence-protected upload arena.
    static void BeginFrame(TextRenderSystem& text, std::uint32_t frameIndex,
        std::uint64_t renderIndex);
    static void Flush(TextRenderSystem& text, D3D12Detail::GraphicsBindings& bindings,
        std::uint32_t width, std::uint32_t height);
    static void DrawCanvasBatch(TextRenderSystem& text,
        D3D12Detail::GraphicsBindings& bindings, std::uint32_t width,
        std::uint32_t height, std::span<const CanvasDraw> draws);
};

} // namespace PhantomCore

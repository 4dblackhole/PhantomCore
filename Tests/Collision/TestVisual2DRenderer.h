#pragma once

#include "PhantomCore.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <variant>

namespace test_support
{
using namespace PhantomCore;

// A Visual2D render system that loads no file and draws nothing, for tests of the screen manager and its Canvases.
class TestVisual2DRenderer final :
    public Visual2DRenderSystem
{
public:
    [[nodiscard]] std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path, ImageFit) override
    {
        if (path.filename() == "missing.png")
        {
            return std::string("Image file was not found.");
        }
        ++imageLoads;
        return ImageHandle{static_cast<std::uint64_t>(imageLoads)};
    }

    [[nodiscard]] std::optional<Size> GetImageSize(
        const ImageHandle image) const noexcept override
    {
        return image ? std::optional{Size{64.0F, 32.0F}}
                     : std::nullopt;
    }

    void SubmitScreen(
        const Visual2DCanvas& canvas,
        const RenderContext&,
        const Point screenOrigin,
        const std::uint32_t canvasZOrder) override
    {
        ++screenSubmissions;
        lastCanvas = &canvas;
        lastOrigin = screenOrigin;
        lastZOrder = canvasZOrder;
    }

    void SubmitPlane(
        const Visual2DCanvas&,
        const RenderContext&,
        const Float4x4&,
        Size,
        const Float4x4&) override
    {
    }

    [[nodiscard]] std::variant<RenderTargetTextureHandle, std::string>
        CreateCanvasRenderTarget(std::uint32_t, std::uint32_t) override
    {
        return {};
    }

    void RenderToTexture(
        const Visual2DCanvas&,
        const RenderTargetTextureHandle&,
        const RenderContext&) override
    {
    }

    int imageLoads{};
    int screenSubmissions{};
    const Visual2DCanvas* lastCanvas{};
    Point lastOrigin{};
    std::uint32_t lastZOrder{};
};

} // namespace test_support

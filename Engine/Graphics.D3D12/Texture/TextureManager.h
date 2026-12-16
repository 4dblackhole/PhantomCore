#pragma once

// Texture feature: WIC decoding, uploads, and SRV descriptor sets.

#include "../../Math/Math.h"
#include "Rendering/ImageFileStamp.h"
#include "Rendering/ImageFit.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <memory>
#include <optional>
#include <span>
#include <variant>
#include <vector>


// One descriptor table reserves this many entries.  Each entry can point
// at an independently sized Texture2D resource; this is not a
// D3D12 Texture2DArray and therefore does not require equal dimensions.
namespace PhantomCore
{
inline constexpr std::uint32_t MaxTexturesPerSet = 64;

struct TextureInfo final
{
    std::uint32_t width{};
    std::uint32_t height{};
    // A texture decoded from a file keeps its smaller levels down to 1x1 (ImageMipChain); pixel textures and render
    // targets have one.
    std::uint16_t mipLevels{1};
    // A file read at a size step (ImageFit) that came out smaller than the file's own size read; it serves only
    // steps up to its own (ImageStepCovers). False for every other texture.
    bool reduced{};
    // The file's stamp when it was read: a later one tells that the texture shows an older version. Empty for every
    // texture that is not a file's.
    std::optional<ImageFileStamp> fileStamp;
};

struct UvTransform final
{
    Float2 scale{1.0F, 1.0F};
    Float2 offset{0.0F, 0.0F};
};

// Read-only texture-set contract exposed to materials and Client code.
// The concrete D3D12 allocation remains private to TextureManager.cpp.
class TextureSet
{
public:
    virtual ~TextureSet();

    TextureSet(const TextureSet&) = delete;
    TextureSet& operator=(const TextureSet&) = delete;

    [[nodiscard]] std::size_t Size() const noexcept;
    [[nodiscard]] const TextureInfo& Info(std::size_t index) const;

    // Returns a centered "cover" transform.  Sampling a rectangular
    // image on the requested aspect ratio crops the excess dimension,
    // filling the complete target without stretching or letterboxing.
    [[nodiscard]] UvTransform MakeCoverUvTransform(
        std::size_t index,
        float targetAspectRatio = 1.0F) const;

protected:
    TextureSet() = default;
    void AppendInfo(TextureInfo info);
    void ReplaceInfo(std::size_t index, TextureInfo info);

private:
    std::vector<TextureInfo> textureInfo_;
};

// Shared by the Client, the materials that sample it, the uploads that fill it until their
// fences, and the render target that owns its texture.
using TextureSetHandle = std::shared_ptr<const TextureSet>;

// One GPU texture that can alternate between a render target and a
// shader resource. Its opaque implementation owns the texture, RTV and
// resource state; TextureManager owns the shared SRV descriptor heap.
class RenderTargetTexture
{
public:
    virtual ~RenderTargetTexture();

    RenderTargetTexture(const RenderTargetTexture&) = delete;
    RenderTargetTexture& operator=(const RenderTargetTexture&) = delete;

    [[nodiscard]] virtual const TextureSetHandle& Textures()
        const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t Width() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t Height() const noexcept = 0;

protected:
    RenderTargetTexture() = default;
};

// Shared by the Client and by Visual2D, which keeps each target it drew into until that
// frame's fence.
using RenderTargetTextureHandle =
    std::shared_ptr<RenderTargetTexture>;

// How full the shader-visible texture heap is. Texture sets, mesh material sets and glyph atlases take blocks of
// MaxTexturesPerSet descriptors; a render target takes one descriptor of its own region, and a block only when
// that region is full. A texture set or atlas that finds every block in use cannot be created.
struct TextureDescriptorUsage final
{
    std::uint32_t blocksInUse{};
    std::uint32_t blockCapacity{};
    std::uint32_t renderTargetDescriptorsInUse{};
    std::uint32_t renderTargetDescriptorCapacity{};
};

enum class ImagePreparation : std::uint8_t { Pending, Ready };
// How far every asked path is, or why the first of them that failed did.
using ImagePreparationStatus = std::variant<ImagePreparation, std::string>;

// Decodes common image formats through WIC and owns the shader-visible
// descriptor heap used by textured materials. Upload lifetimes are retained
// until their fence completes; decoding can be prepared on a worker.
class TextureManager final
{
public:
    TextureManager();
    ~TextureManager();

    TextureManager(const TextureManager&) = delete;
    TextureManager& operator=(const TextureManager&) = delete;

    // Starts or polls decoding on a worker. A failure reaches only a request that names that image, once. A
    // request's fit picks its size step (ImageFitStep): the pixels are taken by a load of the same path and step.
    // The path forms read each file at its own size.
    [[nodiscard]] ImagePreparationStatus PrepareImages(std::span<const ImageRequest> requests);
    [[nodiscard]] ImagePreparationStatus PrepareImages(std::span<const std::filesystem::path> paths);
    // Drops prepared pixels nobody took, also of a decoding still running (its result is dropped on arrival).
    // A request drops its own step; ReleasePreparedFiles drops every step of each file.
    void ReleasePreparedImages(std::span<const ImageRequest> requests);
    void ReleasePreparedFiles(std::span<const std::filesystem::path> paths);
    // An image file that is missing or does not decode is expected (user content): the Try calls return the
    // reason, the text of the first such file, and change nothing. A failing device or WIC itself still throws.
    // A fit reads the file just large enough to cover it (ImageFitExtent of its step); the default keeps its size.
    [[nodiscard]] std::variant<TextureSetHandle, std::string> TryLoadTextureSet(
        std::span<const ImageRequest> requests);
    [[nodiscard]] std::variant<TextureSetHandle, std::string> TryLoadTextureSet(
        std::span<const std::filesystem::path> paths);
    // Append into the same descriptor table while retaining existing slots.
    [[nodiscard]] std::variant<TextureSetHandle, std::string> TryAppendTexture(
        const TextureSetHandle& textureSet, const std::filesystem::path& path, ImageFit fit = {});
    // Pixel textures: tightly packed RGBA8 rows, top row first, exactly width * height * 4 bytes.
    // The pixels are copied. Like files, they must be created on the render thread; another thread or a wrong size
    // is a broken contract (FailContract) before any upload is recorded. A new set needs a free descriptor block:
    // while every block is taken (DescriptorUsage) it, and TryLoadTextureSet, return that reason instead.
    [[nodiscard]] std::variant<TextureSetHandle, std::string> TryCreateTextureSet(
        std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba8);
    [[nodiscard]] std::variant<TextureSetHandle, std::string> TryAppendTexture(const TextureSetHandle& textureSet,
        std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba8);
    // Puts new pixels in slot index of a set. The caller guarantees that no submitted frame still
    // samples that slot (Visual2D retires released image slots through its frame ring first).
    void ReplaceTexture(const TextureSetHandle& textureSet, std::size_t index,
        std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba8);
    // The same for an image file, decoded like TryLoadTextureSet (prepared pixels are used when present).
    // A file that cannot be decoded leaves the slot as it was and its reason is returned.
    [[nodiscard]] std::optional<std::string> TryReplaceTexture(const TextureSetHandle& textureSet,
        std::size_t index, const std::filesystem::path& path, ImageFit fit = {});
    [[nodiscard]] RenderTargetTextureHandle CreateRenderTargetTexture(
        std::uint32_t width, std::uint32_t height);
    // Zero before initialization.
    [[nodiscard]] TextureDescriptorUsage DescriptorUsage() const noexcept;

private:
    friend struct TextureRenderingBackend;
    struct Impl;
    std::unique_ptr<Impl> implementation_;
};

} // namespace PhantomCore

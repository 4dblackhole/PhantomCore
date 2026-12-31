#include "Visual2D/D3D12Visual2DRenderer.h"
#include "Visual2D/DevelopmentDisplay.h"
#include "Contract/ContractFailure.h"
#include "../../Math/DirectXMathBridge.h"
#include "Visual2D/ImageCacheKey.h"
#include "Texture/D3D12TextureRendering.h"
#include "Texture/ImageFileDecoding.h"
#include "Texture/ImageReadQueue.h"
#include "Rendering/ImageMipChain.h"
#include "Renderer/D3D12Error.h"
#include "Renderer/D3D12ResourceDescriptions.h"
#include "Renderer/RenderFrameContext.h"
#include "Renderer/FrameResources.h"
#include "Renderer/MappedBuffer.h"
#include "Renderer/FrameDrawRecord.h"
#include "Mesh/D3D12MeshRendering.h"
#include "Text/D3D12TextRendering.h"
#include "Mesh/MeshRendering.h"

#include "Primitive/RectangleShape.h"
#include "Shader/ShaderCompiler.h"
#include "Text/TextRendering.h"
#include "Text/TextBoundaries.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <map>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace PhantomCore
{
using Microsoft::WRL::ComPtr;


namespace
{
    constexpr std::uint32_t MaximumScreenCanvasZOrder = 31;
    constexpr float ScreenUiDepthRange = 0.10F;
    constexpr float ScreenVisual2DCanvasDepthBand =
        ScreenUiDepthRange /
        static_cast<float>(MaximumScreenCanvasZOrder + 1);
    // A screen Canvas lays out and rasterizes its text for a window this many pixels high, whatever the window.
    constexpr float ScreenTextWindowHeight = 1080.0F;

    // ImagePacket::duotone in the instance data, as ImagePSMain (Visual2DRectangle.hlsl) unpacks it: the two colours
    // as four bytes each with red lowest, then the dark level, the light level and the opaque alpha in three bytes
    // with DuotoneEnabled above them. All zero draws the image's own colours.
    struct PackedDuotone
    {
        std::uint32_t dark{};
        std::uint32_t light{};
        std::uint32_t levels{};
    };
    constexpr std::uint32_t DuotoneEnabled = 1U << 24U;
    constexpr float PackedUnitSteps = 255.0F;
    constexpr std::uint32_t PackedUnitBits = 8;

    // A value limited to 0..1 in one byte, to the nearest step. A NaN packs as 0.
    [[nodiscard]] std::uint32_t PackUnit(const float value) noexcept
    {
        const float unit = value > 0.0F ? std::min(value, 1.0F) : 0.0F;
        return static_cast<std::uint32_t>(std::lround(unit * PackedUnitSteps));
    }

    // Four such bytes, the first lowest.
    [[nodiscard]] std::uint32_t PackUnits(const std::array<float, 4>& values) noexcept
    {
        std::uint32_t packed = 0;
        for (std::size_t index = values.size(); index-- > 0;)
            packed = (packed << PackedUnitBits) | PackUnit(values[index]);
        return packed;
    }

    [[nodiscard]] PackedDuotone Pack(const ImageDuotone& duotone) noexcept
    {
        const Color& dark = duotone.dark;
        const Color& light = duotone.light;
        return {PackUnits({dark.red, dark.green, dark.blue, dark.alpha}),
                PackUnits({light.red, light.green, light.blue, light.alpha}),
                PackUnits({duotone.darkLevel, duotone.lightLevel, duotone.opaqueAlpha, 0.0F}) | DuotoneEnabled};
    }
    // Descriptor blocks (TextureManager::DescriptorUsage) left for what cannot be given back: while no more are free,
    // a new file image takes a kept image's slot instead of a new page.
    constexpr std::uint32_t ReservedDescriptorBlocks = 4;
    // The time one frame spends on uploading images the worker has read. An upload is not cut short, so a frame
    // that starts a large image inside this time goes over it by that image.
    constexpr std::chrono::microseconds FrameImageUploadTime{2000};
    // The status of an image whose read ended and whose upload did not come back (it threw: a lost device). The
    // image is neither ready nor waiting for anything.
    constexpr std::string_view UploadCutShortReason = "The image's upload was cut short.";
    // UTF-16 units of one label that are drawn.
    constexpr std::size_t MaximumLabelUnits = MaximumDrawnTextUnits;

    // A cache key's path as the plain ASCII a diagnostic record holds; any other character becomes '?'.
    [[nodiscard]] std::string AsciiText(const std::wstring_view text)
    {
        std::string ascii;
        ascii.reserve(text.size());
        for (const wchar_t character : text)
            ascii.push_back(character < 0x80 ? static_cast<char>(character) : '?');
        return ascii;
    }

    // Target pixels a logical unit of a screen Canvas's text is made at. Resizing the window changes only the
    // transform, so the same glyph images serve every size. A Canvas without a window scale keeps one to one.
    [[nodiscard]] float ScreenTextScale(const Visual2DCanvas& canvas) noexcept
    {
        return canvas.ScaleMode() == CanvasScaleMode::FixedHeight
            ? ScreenTextWindowHeight / canvas.ReferenceSize().height
            : canvas.PixelScale();
    }

    // The part of a label's text that is drawn. A cut never splits a surrogate pair.
    [[nodiscard]] std::wstring_view DrawnText(const std::wstring_view text) noexcept
    {
        if (text.size() <= MaximumLabelUnits)
            return text;
        const bool splitsPair = IS_HIGH_SURROGATE(text[MaximumLabelUnits - 1]);
        return text.substr(0, splitsPair ? MaximumLabelUnits - 1 : MaximumLabelUnits);
    }

    // The GPU memory of a texture's pixels: RGBA8, every level.
    [[nodiscard]] std::uint64_t TextureBytes(const TextureInfo& info) noexcept
    {
        constexpr std::uint64_t PixelBytes = 4;
        std::uint64_t pixels = 0;
        for (std::uint32_t level = 0; level < info.mipLevels; ++level)
            pixels += static_cast<std::uint64_t>(std::max(info.width >> level, 1U)) * std::max(info.height >> level, 1U);
        return pixels * PixelBytes;
    }

    [[nodiscard]] Float4 ToFloat4(
        const Color color) noexcept
    {
        return {color.red, color.green, color.blue, color.alpha};
    }

    // The text system's alignment for each Visual2D alignment; anything else is leading.
    constexpr std::array<std::pair<TextAlignment, TextHorizontalAlignment>, 2> TextAlignments{{
        {TextAlignment::Center, TextHorizontalAlignment::Center},
        {TextAlignment::Trailing, TextHorizontalAlignment::Trailing},
    }};

    [[nodiscard]] TextHorizontalAlignment ToTextAlignment(const TextAlignment alignment) noexcept
    {
        const auto found = std::ranges::find(TextAlignments, alignment, &decltype(TextAlignments)::value_type::first);
        return found != TextAlignments.end() ? found->second : TextHorizontalAlignment::Leading;
    }

    [[nodiscard]] Float4 ToPixelClipRect(
        const std::optional<Rect>& clipBounds,
        const Size canvasSize,
        const float scaleX,
        const float scaleY,
        const Point screenOrigin,
        const float targetWidth,
        const float targetHeight) noexcept
    {
        if (!clipBounds.has_value())
        {
            return {0.0F, 0.0F, targetWidth, targetHeight};
        }
        const Rect& clip = *clipBounds;
        const float left = screenOrigin.x +
            (canvasSize.width * 0.5F + clip.x) * scaleX;
        const float top = screenOrigin.y +
            (canvasSize.height * 0.5F - clip.y - clip.height) * scaleY;
        return {
            std::clamp(left, 0.0F, targetWidth),
            std::clamp(top, 0.0F, targetHeight),
            std::clamp(
                left + clip.width * scaleX,
                0.0F,
                targetWidth),
            std::clamp(
                top + clip.height * scaleY,
                0.0F,
                targetHeight)};
    }

    [[nodiscard]] bool IsPositiveFinite(const Size size) noexcept
    {
        if (!std::isfinite(size.width) || !std::isfinite(size.height))
            return false;
        return size.width > 0.0F && size.height > 0.0F;
    }

    using D3D12Detail::BufferDescription;

    // Visits a variant with one lambda per alternative.
    template <class... Visitors>
    struct Overloaded : Visitors...
    {
        using Visitors::operator()...;
    };

    // The render-texture pipeline of a Visual2D primitive: straight-alpha blending into an RGBA8 target, no
    // culling and no depth. CreateScreenPipeline derives the screen variant from it. The description points into
    // the shader blobs, which must outlive its use.
    [[nodiscard]] D3D12_GRAPHICS_PIPELINE_STATE_DESC MakeTexturePassPipelineDescription(
        ID3D12RootSignature& rootSignature, ID3DBlob& vertexShader, ID3DBlob& pixelShader) noexcept
    {
        // One render target (the canvas texture, slot 0), not multisampled.
        constexpr UINT targetCount = 1;
        constexpr std::size_t target = 0;
        constexpr UINT samplesPerPixel = 1;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = &rootSignature;
        pipeline.VS = {vertexShader.GetBufferPointer(), vertexShader.GetBufferSize()};
        pipeline.PS = {pixelShader.GetBufferPointer(), pixelShader.GetBufferSize()};
        D3D12_RENDER_TARGET_BLEND_DESC& blend = pipeline.BlendState.RenderTarget[target];
        blend.BlendEnable = TRUE;
        blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
        blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        blend.BlendOp = D3D12_BLEND_OP_ADD;
        blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pipeline.SampleMask = UINT_MAX;
        pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pipeline.RasterizerState.DepthClipEnable = TRUE;
        pipeline.DepthStencilState.DepthEnable = FALSE;
        pipeline.DepthStencilState.StencilEnable = FALSE;
        pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pipeline.NumRenderTargets = targetCount;
        pipeline.RTVFormats[target] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pipeline.SampleDesc.Count = samplesPerPixel;
        return pipeline;
    }

    // A canvas texture pass of the open frame. End turns the target back into a shader resource and binds the
    // frame's own viewport, scissor and render targets again. A pass left by a throw (RecordCanvases throws
    // once for a font that fails to load) is ended on the way out, so the frame's later draws still go to
    // the frame's targets.
    class CanvasTexturePass final
    {
    public:
        // A canvas texture starts transparent; the canvas draws over it.
        static constexpr Float4 ClearColor{0.0F, 0.0F, 0.0F, 0.0F};

        CanvasTexturePass(TextureManager& textures, ID3D12GraphicsCommandList& commands,
            const RenderTargetTextureHandle& target, const RenderFrameContext& frame)
            : textures_(textures), commands_(commands), target_(target), frame_(frame)
        {
            TextureRenderingBackend::BeginRenderTargetPass(textures_, commands_, target_, ClearColor);
        }
        ~CanvasTexturePass()
        {
            if (ended_)
                return;
            try
            {
                End();
            }
            // style-allow(catch): a destructor must not throw while another exception unwinds.
            catch (...)
            {
                // The exception that left the pass is the one reported; this one would only hide it.
            }
        }
        CanvasTexturePass(const CanvasTexturePass&) = delete;
        CanvasTexturePass& operator=(const CanvasTexturePass&) = delete;

        void End()
        {
            ended_ = true;
            TextureRenderingBackend::EndRenderTargetPass(textures_, commands_, target_);
            commands_.RSSetViewports(1, &frame_.viewport);
            commands_.RSSetScissorRects(1, &frame_.scissorRectangle);
            commands_.OMSetRenderTargets(1, &frame_.renderTargetView, FALSE, &frame_.depthStencilView);
        }

    private:
        // Borrowed from RecordCanvasTexture, whose open frame and arguments outlive this scope.
        TextureManager& textures_;                  // style-allow(reference-member): one RecordCanvasTexture call
        ID3D12GraphicsCommandList& commands_;       // style-allow(reference-member): one RecordCanvasTexture call
        const RenderTargetTextureHandle& target_;   // style-allow(reference-member): one RecordCanvasTexture call
        const RenderFrameContext& frame_;           // style-allow(reference-member): one RecordCanvasTexture call
        bool ended_{};
    };
}

struct D3D12Visual2DRenderer::Impl
{
    explicit Impl(IEngineDiagnosticSink& sink) noexcept : diagnostics(sink) {}

    struct RectangleInstance
    {
        Float4 bounds{};
        Float4 color{};
        Float4x4 transform{};
        Float4 clipRectPixels{};
        Float4 roundedRectLocal{};
        float cornerRadiusLocal{};
        std::uint32_t padding[3]{};
    };

    struct VisualInstance
    {
        Float4 bounds{};
        Float4 color{};
        Float4x4 transform{};
        Float4 uvTransform{};
        Float4 clipRectPixels{};
        Float4 roundedRectLocal{};
        float cornerRadiusLocal{};
        std::uint32_t textureIndex{NoTextureIndex};
        // ImagePacket::duotone as ImagePSMain reads it; all zero draws the image's own colours.
        PackedDuotone duotone{};
        // 1 for a texture whose colours are multiplied by their alpha already: a canvas image.
        std::uint32_t premultiplied{};
        std::uint32_t padding[2]{};
    };

    static_assert(sizeof(RectangleInstance) == 144);
    static_assert(sizeof(VisualInstance) == 176);

    struct FrameBufferPage
    {
        D3D12Detail::MappedBuffer buffer;
        std::size_t capacity{};
        std::size_t used{};
    };

    struct FrameUploadArena
    {
        std::vector<FrameBufferPage> pages;
        std::uint64_t renderIndex{};
    };

    struct ImageResource
    {
        std::uint32_t pageIndex{};
        std::uint32_t textureIndex{};
    };

    struct ImagePage
    {
        TextureSetHandle textures;
        // Pixel pages hold CreatePixelImage textures; file images never share them.
        bool pixels{};
        // The render target of a canvas image (CreateCanvasImage), the only texture of its page. A page whose image
        // is gone is empty and waits in canvasSlots for the next one.
        RenderTargetTextureHandle canvas{};
    };

    // A canvas image whose picture is not drawn yet: what its Canvas held when it was made.
    struct UndrawnCanvasImage
    {
        std::uint32_t pageIndex{};
        Size logicalSize{};
        std::vector<DrawPacket> commands;
    };

    // A released image slot (pixel or file) waits until the GPU finished every frame that could sample it: until the
    // frame fence completes reusableAt.
    struct RetiredImageSlot
    {
        std::uint32_t pageIndex{};
        std::uint32_t textureIndex{};
        std::uint64_t reusableAt{};
    };

    // The released slots of one kind of image page: retired ones wait for their frames, then become free for
    // the next image of that kind. Every slot is live, kept, retired or free, so neither list holds more than the
    // slots made; room for that many is taken when a slot is made, and releasing an image never allocates.
    class ImageSlotPool final
    {
    public:
        std::vector<ImageResource> free;

        // A slot was added to one of this kind's pages. Throws only when there is no memory for its room.
        void AddSlot()
        {
            free.reserve(slots_ + 1);
            retired_.reserve(slots_ + 1);
            ++slots_;
        }
        void Retire(const RetiredImageSlot slot) noexcept
        {
            if (Waiting() + free.size() >= slots_)
                FailContract("A Visual2D image slot was retired that its pages do not hold.");
            // The reclaimed entries before the front make room again; erasing them moves plain values only.
            if (retired_.size() == retired_.capacity())
            {
                retired_.erase(retired_.begin(), retired_.begin() + static_cast<std::ptrdiff_t>(front_));
                front_ = 0;
            }
            retired_.push_back(slot);
        }
        [[nodiscard]] bool HasRetired() const noexcept { return front_ < retired_.size(); }
        [[nodiscard]] const RetiredImageSlot& OldestRetired() const noexcept { return retired_[front_]; }
        void ReclaimOldest() noexcept
        {
            free.push_back({retired_[front_].pageIndex, retired_[front_].textureIndex});
            ++front_;
            if (front_ == retired_.size())
            {
                retired_.clear();
                front_ = 0;
            }
        }
        void Clear() noexcept
        {
            free.clear();
            retired_.clear();
            front_ = 0;
            slots_ = 0;
        }

    private:
        [[nodiscard]] std::size_t Waiting() const noexcept { return retired_.size() - front_; }

        // In release order; the entries before front_ are free again.
        std::vector<RetiredImageSlot> retired_;
        std::size_t front_{};
        std::size_t slots_{};
    };

    // The cache key of a file image: its path's key and the size step it was read at (to forget it on release).
    struct FileImageKey
    {
        std::wstring path;
        std::uint32_t step{};
    };

    // A file slot's users and the size step its texture was read at (a borrower's own step may be smaller).
    struct FileSlotUse
    {
        std::uint32_t users{};
        std::uint32_t readStep{};
    };

    // A live image: its slot and, for a file image, its key. A pixel image has no key.
    struct LiveImage
    {
        ImageResource slot;
        std::optional<FileImageKey> fileKey;
        // False while the slot's texture is not there (UnreadSlot): the image then draws nothing.
        bool drawable{true};
    };

    // A file slot in use whose texture is not there: its file is being read on the worker, or was not read. Its
    // texture info is what the file's header promised, so its handles have a size meanwhile.
    struct UnreadSlot
    {
        // The read that fills the slot; none once it is over.
        std::optional<std::uint64_t> read;
        // Why the slot got no texture; empty while the read runs.
        std::string failure;
        // The live handles that use the slot: they draw once it is filled.
        std::vector<std::uint64_t> handles;
    };
    // Whether a file slot has its texture, still waits for its read, or will get none (its read failed).
    enum class SlotFill { Filled, BeingRead, Failed };

    // One Canvas pass. The renderer keeps these as slots and refills commands each frame, so the packet
    // vectors keep their capacity; a slot's packets are cleared once recorded, which drops their shared
    // payloads at the same point as before.
    struct CanvasDrawing
    {
        Size logicalSize{};
        Point origin{};
        float scaleX{};
        float scaleY{};
        // Target pixels a logical unit of text is laid out and rasterized at.
        Float2 textScale{};
        std::uint32_t zOrder{};
        std::vector<DrawPacket> commands;
    };

    // Clears the packets collected for a pass when it ends, normally or by an exception.
    struct RecordedPackets final
    {
        explicit RecordedPackets(std::vector<DrawPacket>& collected) noexcept : packets(collected)
        {
        }
        ~RecordedPackets()
        {
            packets.clear();
        }
        RecordedPackets(const RecordedPackets&) = delete;
        RecordedPackets& operator=(const RecordedPackets&) = delete;

        // A slot of the Impl that runs the pass; it outlives this guard on the stack.
        std::vector<DrawPacket>& packets; // style-allow(reference-member): one recorded pass
    };

    struct CanvasTarget;

    // What differs between the screen pass and a render-texture pass: the pipelines, the text path, and the
    // screen's depth bands. Impl holds one of each and every CanvasTarget names one.
    struct TargetPolicy
    {
        // Screen primitives get depths inside their Canvas Z band, so they test against the world, and rows
        // that their clip hides entirely are skipped before text shaping. A texture pass draws everything at
        // depth 0. Each recorded draw reports it too.
        bool screen;
        // Members of the Impl that holds this policy, which outlives it.
        // style-allow(reference-member): a sibling in Impl; a ComPtr has no anchor
        const ComPtr<ID3D12PipelineState>& rectanglePipeline;
        // style-allow(reference-member): a sibling in Impl; a ComPtr has no anchor
        const ComPtr<ID3D12PipelineState>& imagePipeline;
        TextLayoutHandle (Impl::*resolveText)(
            const TextContentHandle& source, TextDrawCommand& command, std::uint64_t renderIndex);
        void (Impl::*drawText)(const CanvasTarget& target);
    };

    struct CanvasTarget
    {
        // The frame's command list and what it has bound; every batch binds through it.
        D3D12Detail::GraphicsBindings& bindings; // style-allow(reference-member): one recorded pass
        std::uint32_t frameIndex;
        std::uint32_t width;
        std::uint32_t height;
        std::uint64_t renderIndex;
        const TargetPolicy& policy; // style-allow(reference-member): one recorded pass
        bool flattenDepth{};
    };

    // The batch being collected while a pass records its Canvases. At most one list holds entries: an entry
    // of another kind, or an image of another page, draws the batch first, which keeps paint order. The lists
    // keep their capacity from pass to pass.
    struct CanvasBatch
    {
        std::vector<RectangleInstance> rectangles;
        std::vector<VisualInstance> images;
        std::uint32_t imagePage{};
        std::vector<TextRenderingBackend::CanvasDraw> text;

        void Clear() noexcept
        {
            rectangles.clear();
            images.clear();
            text.clear();
        }
    };

    // One primitive placed in its target: the Canvas scale and centre, its depth and pixel clip, and its
    // local-to-pixel transform before the move to the Canvas centre.
    struct PrimitivePlacement
    {
        float scaleX;
        float scaleY;
        Float2 textScale;
        Point center;
        float depth;
        Float4 clip;
        Float4x4 localToPixels;
    };

    struct PlaneDrawing
    {
        RenderTargetTextureHandle target;
        MaterialInstanceHandle material;
    };

    struct FrameRenderTargetLifetime
    {
        std::vector<RenderTargetTextureHandle> targets;
        std::uint64_t renderIndex{};
    };

    ~Impl()
    {
        Shutdown();
    }

    [[nodiscard]] static bool UsesDefaultFont(const TextFont& font) noexcept
    {
        if (font.source == TextFontSource::Memory)
            return font.bytes.empty();
        return font.source == TextFontSource::Default || font.value.empty();
    }

    // The font cache key: the lower-case family or normalized path, or the address and size of memory bytes.
    [[nodiscard]] static std::wstring FontKey(const TextFont& font)
    {
        if (font.source == TextFontSource::Memory)
        {
            return L"memory:" + std::to_wstring(reinterpret_cast<std::uintptr_t>(font.bytes.data())) + L":" +
                   std::to_wstring(font.bytes.size());
        }
        std::wstring key = font.source == TextFontSource::System
            ? L"system:"
            : L"file:";
        key += font.source == TextFontSource::File
            ? std::filesystem::path(font.value).lexically_normal().generic_wstring()
            : font.value;
        std::ranges::transform(
            key,
            key.begin(),
            [](const wchar_t character)
            {
                return static_cast<wchar_t>(std::towlower(character));
            });
        return key;
    }

    [[nodiscard]] static std::variant<FontHandle, std::string> LoadFont(
        TextRenderSystem& rendering, const TextFont& font)
    {
        // How each font source loads; a source not listed is a file, as TextFontSource::File.
        using FontLoader = std::variant<FontHandle, std::string> (*)(TextRenderSystem&, const TextFont&);
        constexpr std::array<std::pair<TextFontSource, FontLoader>, 2> FontLoaders{{
            {TextFontSource::System,
             [](TextRenderSystem& rendering, const TextFont& font) { return rendering.TryLoadSystemFont(font.value); }},
            {TextFontSource::Memory,
             [](TextRenderSystem& rendering, const TextFont& font) { return rendering.TryLoadFontMemory(font.bytes); }},
        }};
        const auto found = std::ranges::find(FontLoaders, font.source, &decltype(FontLoaders)::value_type::first);
        if (found != FontLoaders.end())
            return found->second(rendering, font);
        return rendering.TryLoadFontFile(std::filesystem::path(font.value));
    }

    // A font that does not load (an uninstalled family, a missing file, bytes that are not a font) is an expected
    // failure: its reason goes once to the run's diagnostics, and the cache keeps an empty handle for it, so its
    // text is not drawn and later resolves do not read it again. No other font takes its place.
    // The renderer's default font, Segoe UI, which every supported Windows has.
    [[nodiscard]] static FontHandle RequireDefaultFont(TextRenderSystem& rendering)
    {
        auto loaded = rendering.TryLoadSystemFont(L"Segoe UI");
        if (const std::string* const failure = std::get_if<std::string>(&loaded))
            // style-allow(throw): a real error (2-A): a Windows without Segoe UI cannot start; Engine::Run reports it.
            throw std::runtime_error(*failure);
        return std::get<FontHandle>(std::move(loaded));
    }

    [[nodiscard]] static FontHandle ResolveFont(
        TextRenderSystem& rendering,
        const FontHandle& defaultFont,
        std::unordered_map<std::wstring, FontHandle>& cache,
        const TextFont& font,
        IEngineDiagnosticSink& diagnostics)
    {
        if (UsesDefaultFont(font))
        {
            return defaultFont;
        }

        std::wstring key = FontKey(font);
        if (const auto found = cache.find(key); found != cache.end())
        {
            return found->second;
        }

        std::variant<FontHandle, std::string> loaded = LoadFont(rendering, font);
        if (const std::string* const failure = std::get_if<std::string>(&loaded))
        {
            cache.emplace(std::move(key), FontHandle{});
            diagnostics.OnEngineRecord("Visual2D font not loaded, its text is not drawn: " + *failure);
            return {};
        }
        FontHandle resolved = std::get<FontHandle>(std::move(loaded));
        cache.emplace(std::move(key), resolved);
        return resolved;
    }

    struct TextVariant
    {
        float fontSize{};
        Float2 area{};
        bool caretStops{};
        std::uint64_t lastUsed{};
        TextLayoutHandle layout;
    };
    struct RetainedText
    {
        std::weak_ptr<const TextContent> source;
        FontHandle font;
        std::vector<TextVariant> variants;
    };
    using TextCache = std::unordered_map<const TextContent *, RetainedText>;

    // What one text path (the screen's or the render textures') resolves layouts with, next to its
    // TextRenderSystem: the default font, the fonts loaded by key and the retained layouts.
    struct TextPath
    {
        FontHandle defaultFont;
        std::unordered_map<std::wstring, FontHandle> fonts;
        TextCache cache;
    };

    void PruneTextCaches(std::uint64_t renderIndex)
    {
        if (textPruneIndex == renderIndex)
            return;
        textPruneIndex = renderIndex;
        const auto expired = [](const auto &item) { return item.second.source.expired(); };
        std::erase_if(screenText.cache, expired);
        std::erase_if(textureText.cache, expired);
    }

    [[nodiscard]] static bool SameArea(const Float2 left, const Float2 right) noexcept
    {
        return left.x == right.x && left.y == right.y;
    }

    static TextLayoutHandle ResolveLayout(TextRenderSystem &rendering, TextPath &path,
                                          const TextContentHandle &source, TextDrawCommand &command,
                                          std::uint64_t renderIndex, IEngineDiagnosticSink& diagnostics)
    {
        if (!source)
            FailContract("A Visual2D text packet requires content.");
        auto &retained = path.cache[source.get()];
        if (retained.source.expired())
        {
            // Publish only after font resolution succeeds, so a failed
            // file/font lookup cannot leave a partially initialized entry.
            auto font = ResolveFont(rendering, path.defaultFont, path.fonts, source->font, diagnostics);
            retained = {};
            retained.source = source;
            retained.font = std::move(font);
        }
        // A font that failed has been reported once (ResolveFont); its text is not drawn.
        if (!retained.font)
            return {};
        command.style.font = retained.font;
        command.horizontalAlignment = ToTextAlignment(source->alignment);
        command.style.fontWeight = source->fontWeight;
        for (auto &variant : retained.variants)
            if (variant.fontSize == command.style.fontSizePixels && SameArea(variant.area, command.layoutSizePixels) &&
                variant.caretStops == command.measureCaretStops)
            {
                variant.lastUsed = renderIndex;
                return variant.layout;
            }
        // Keep variants actually used together (e.g. combo header + popup),
        // while replacing obsolete resize variants rather than accumulating them.
        std::erase_if(retained.variants,
                      [renderIndex](const auto &variant) { return variant.lastUsed != renderIndex; });
        auto layout = rendering.CreateLayout(DrawnText(source->value), command);
        retained.variants.push_back(
            {command.style.fontSizePixels, command.layoutSizePixels, command.measureCaretStops, renderIndex, layout});
        return layout;
    }

    void Initialize(MeshRenderSystem &meshes, TextRenderSystem &text, const DXGI_FORMAT depthStencilFormat,
                    D3D12Detail::FrameDrawRecorder *const recorder, const D3D12Detail::FrameFence &fence,
                    const ReleasedImageLimits limits)
    {
        frameDraws = recorder;
        if (initialized)
        {
            FailContract("The D3D12 Visual2D renderer is already initialized.");
        }
        if (MeshRenderingBackend::Device(meshes) == nullptr)
        {
            FailContract("The mesh renderer has no D3D12 device.");
        }

        releasedImages = ReleasedImageCache(limits);
        imageReads.emplace();
        frameFence = Borrowed<const D3D12Detail::FrameFence>(fence);
        meshRendering = meshes;
        screenTextRendering = text;
        device = MeshRenderingBackend::Device(meshes);

        // Visual2D world matrices scale this mesh directly to the requested
        // pixel/logical Bounds. RectangleShape defaults to 2x2, so use an
        // explicit 1x1 unit quad to keep rendering and hit-test sizes equal.
        const RectangleShape rectangle(1.0F, 1.0F);
        imageMesh = meshes.CreateMesh<
            VertexPositionUvColor>(rectangle);
        // Before anything else takes descriptors: the mark is for the time the heap has none left.
        planeWithoutTargetMark.Create(meshes);
        screenText.defaultFont = RequireDefaultFont(text);

        TextRenderingBackend::Initialize(
            textureTextRendering,
            *device,
            meshes.Textures(),
            frameDraws,
            DXGI_FORMAT_R8G8B8A8_UNORM);
        textureText.defaultFont = RequireDefaultFont(textureTextRendering);
        CreateRectanglePipeline(depthStencilFormat);
        CreateVisualPipeline(depthStencilFormat);
        initialized = true;
    }

    void Shutdown() noexcept
    {
        // The pages unmap as they are released.
        for (FrameUploadArena& arena : rectangleArenas)
            arena = {};
        for (FrameUploadArena& arena : visualArenas)
            arena = {};
        pendingBatch = {};
        screenCanvases.clear();
        screenCanvasCount = 0;
        textureDrawing = {};
        planeDrawings.clear();
        planeDrawingCount = 0;
        screenRectanglePipeline.Reset();
        screenImagePipeline.Reset();
        rectanglePipeline.Reset();
        rectangleRootSignature.Reset();
        visualPipeline.Reset();
        visualRootSignature.Reset();
        textureText.fonts.clear();
        textureText.cache.clear();
        screenText.cache.clear();
        textPruneIndex = 0;
        textureText.defaultFont.reset();
        TextRenderingBackend::Shutdown(textureTextRendering);
        screenText.fonts.clear();
        screenText.defaultFont.reset();
        // Joins the worker, here and never in a frame; what it still read is dropped with it.
        imageReads.reset();
        unreadSlots.clear();
        slotsByRead.clear();
        imagesByHandle.clear();
        imageHandlesByPath.clear();
        fileSlotUses.clear();
        releasedImages.Clear();
        imagePages.clear();
        fileImagePage.reset();
        pixelSlots.Clear();
        fileSlots.Clear();
        canvasSlots.Clear();
        undrawnCanvasImages.clear();
        renderTargetsInFlight = {};
        nextImageHandle = 1;
        planeWithoutTargetMark.Release();
        planeWithoutTarget = false;
        planeWithoutTargetReported = false;
        imageMesh.reset();
        screenTextRendering.Reset();
        meshRendering.Reset();
        frameFence.Reset();
        device = nullptr;
        initialized = false;
    }

    // Ends the frame's screen Canvas list: the used slots drop their packets and keep their capacity.
    void ReleaseScreenCanvases() noexcept
    {
        for (std::size_t index = 0; index < screenCanvasCount; ++index)
        {
            screenCanvases[index].commands.clear();
        }
        screenCanvasCount = 0;
    }

    [[nodiscard]] static Rect TransformBounds(
        const Rect bounds,
        const Float4x4& transform) noexcept
    {
        const DirectX::XMMATRIX matrix =
            NativeMath::LoadFloat4x4(transform);
        const DirectX::XMVECTOR corners[]{
            DirectX::XMVectorSet(bounds.x, bounds.y, 0.0F, 1.0F),
            DirectX::XMVectorSet(
                bounds.x + bounds.width, bounds.y, 0.0F, 1.0F),
            DirectX::XMVectorSet(
                bounds.x, bounds.y + bounds.height, 0.0F, 1.0F),
            DirectX::XMVectorSet(
                bounds.x + bounds.width,
                bounds.y + bounds.height,
                0.0F,
                1.0F)};
        float minimumX = std::numeric_limits<float>::max();
        float minimumY = std::numeric_limits<float>::max();
        float maximumX = std::numeric_limits<float>::lowest();
        float maximumY = std::numeric_limits<float>::lowest();
        for (const DirectX::XMVECTOR corner : corners)
        {
            const DirectX::XMVECTOR transformed =
                DirectX::XMVector3TransformCoord(corner, matrix);
            minimumX = std::min(minimumX, DirectX::XMVectorGetX(transformed));
            minimumY = std::min(minimumY, DirectX::XMVectorGetY(transformed));
            maximumX = std::max(maximumX, DirectX::XMVectorGetX(transformed));
            maximumY = std::max(maximumY, DirectX::XMVectorGetY(transformed));
        }
        return {minimumX, minimumY, maximumX - minimumX, maximumY - minimumY};
    }

    // A file that cannot be opened returns its reason before any slot, page or handle is taken. One that opens gets
    // its slot and handle here and its texture from the worker (AdvanceImageLoads).
    [[nodiscard]] std::variant<ImageHandle, std::string> LoadImageFile(
        const std::filesystem::path& path, const ImageFit fit, const std::filesystem::path& fallback)
    {
        if (!initialized || meshRendering == nullptr)
            FailContract("Loading a Visual2D image requires an initialized renderer.");
        // An empty path can come from content (a skin entry left blank): a reason, as a file that does not load.
        if (path.empty())
            return std::string("Loading a Visual2D image requires a path.");

        const std::filesystem::path normalized = path.lexically_normal();
        const FileImageKey cacheKey{Visual2DDetail::ImageCacheKey(normalized), ImageFitStep(fit)};
        if (const std::optional<std::uint64_t> held = HeldImage(cacheKey))
            return ImageHandle{*held};
        DropOutdatedImages(cacheKey.path, normalized);
        // Another step's live image that covers this one lends its slot. The request still gets a handle of its own,
        // so each holder releases only its own (the slot stays while any handle uses it). A texture that is there
        // comes before one still on its way, so what can be drawn now is.
        if (const std::optional<ImageResource> covering = CoveringSlot(cacheKey, SlotFill::Filled))
            return RememberFileImage(cacheKey, *covering, cacheKey.step);
        // So does a released image that was kept: its slot still holds the texture, whatever frames sample it.
        if (const std::optional<ReleasedImageCache::Entry> kept = TakeKeptImage(cacheKey))
            return RememberFileImage(cacheKey, ResourceOf(kept->slot), kept->step);
        // A covering read on its way is borrowed rather than read twice.
        if (const std::optional<ImageResource> covering = CoveringSlot(cacheKey, SlotFill::BeingRead))
            return RememberFileImage(cacheKey, *covering, cacheKey.step);

        std::variant<D3D12Detail::ImageFileHeader, std::string> header = D3D12Detail::ReadImageFileHeader(normalized);
        if (std::string* const failure = std::get_if<std::string>(&header))
        {
            // A file that cannot be opened has no image of its own: its stand-in's is given, read like any other.
            if (fallback.empty())
                return std::move(*failure);
            std::variant<ImageHandle, std::string> replaced = LoadImageFile(fallback, fit, {});
            if (std::holds_alternative<ImageHandle>(replaced))
                return replaced;
            return std::move(*failure);
        }

        // The texture the worker will decode, known from the header: the handle has its size from now on.
        const D3D12Detail::ImageFileHeader& file = std::get<D3D12Detail::ImageFileHeader>(header);
        const D3D12Detail::DecodedExtent extent = D3D12Detail::DecodedExtentOf(file.width, file.height, cacheKey.step);
        TextureInfo expected{};
        expected.width = extent.width;
        expected.height = extent.height;
        expected.mipLevels = static_cast<std::uint16_t>(MipLevelsOf(extent.width, extent.height).size());
        expected.reduced = extent.reduced;
        std::variant<ImageResource, std::string> reserved = ReserveFileSlot(expected);
        if (std::string* const failure = std::get_if<std::string>(&reserved))
            return std::move(*failure);
        const ImageResource resource = std::get<ImageResource>(reserved);

        const std::uint64_t read = imageReads->Start({normalized, cacheKey.step, fallback.lexically_normal()});
        unreadSlots[SlotKey(resource)].read = read;
        slotsByRead.emplace(read, SlotKey(resource));
        return RememberFileImage(cacheKey, resource, cacheKey.step);
    }

    // A file slot for a texture that comes later, with the info that texture will have. File images fill their own
    // pages; pixel pages may sit between them. A released file slot whose frames have completed is taken first, so
    // loading and releasing keeps the descriptor blocks bounded. Only a new page can fail: while every descriptor
    // block is taken its reason is returned and nothing is used up.
    [[nodiscard]] std::variant<ImageResource, std::string> ReserveFileSlot(const TextureInfo& expected)
    {
        ReclaimRetiredSlots(fileSlots);
        TextureManager& textures = meshRendering->Textures();
        const bool requiresNewPage = !fileImagePage ||
            imagePages[*fileImagePage].textures->Size() >= MaxTexturesPerSet;
        if (requiresNewPage && fileSlots.free.empty() && DescriptorBlocksLow(textures))
            FreeOldestKeptSlot();
        if (!fileSlots.free.empty())
        {
            const ImageResource resource = fileSlots.free.back();
            // A slot of an existing set takes no block, so this cannot return a reason.
            static_cast<void>(TextureRenderingBackend::ReserveTexture(
                textures, imagePages[resource.pageIndex].textures, resource.textureIndex, expected));
            fileSlots.free.pop_back();
            return resource;
        }
        if (requiresNewPage)
        {
            std::variant<TextureSetHandle, std::string> reserved =
                TextureRenderingBackend::ReserveTexture(textures, nullptr, std::nullopt, expected);
            if (std::string* const failure = std::get_if<std::string>(&reserved))
                return std::move(*failure);
            ImagePage page{};
            page.textures = std::get<TextureSetHandle>(std::move(reserved));
            imagePages.push_back(std::move(page));
            fileImagePage = imagePages.size() - 1;
        }
        else
        {
            // The next slot of the open page takes no block either.
            static_cast<void>(TextureRenderingBackend::ReserveTexture(
                textures, imagePages[*fileImagePage].textures, std::nullopt, expected));
        }
        fileSlots.AddSlot();

        const auto pageIndex = static_cast<std::uint32_t>(*fileImagePage);
        return ImageResource{pageIndex, static_cast<std::uint32_t>(imagePages[pageIndex].textures->Size() - 1)};
    }

    // Uploads the images the worker has read, oldest first, until share is used up (always at least one, so reading
    // moves on whatever an upload costs); without a share, all of them. The upload joins the open batch, which
    // the renderer submits before the next frame's draws, so an image is drawable from the frame that calls this.
    void AdvanceImageLoads(const std::optional<std::chrono::nanoseconds> share)
    {
        // Nothing is being read in almost every frame: no lock is taken then.
        if (slotsByRead.empty())
            return;
        const auto start = std::chrono::steady_clock::now();
        while (std::optional<D3D12Detail::FinishedImageRead> finished = imageReads->TakeFinished())
        {
            FinishRead(*finished);
            if (share && std::chrono::steady_clock::now() - start >= *share)
                break;
        }
    }

    // Every image that is still being read, now: waits for the worker and uploads without a share.
    void FinishImageLoads()
    {
        while (!slotsByRead.empty())
        {
            if (imageReads->Outstanding() == 0)
                FailContract("A Visual2D image waits for a read that the worker does not have.");
            imageReads->WaitForFinished();
            AdvanceImageLoads(std::nullopt);
        }
    }

    // Puts a finished read's pixels into its slot, whose handles draw from then on, or keeps why it has none.
    void FinishRead(D3D12Detail::FinishedImageRead& finished)
    {
        const auto pending = slotsByRead.find(finished.id);
        if (pending == slotsByRead.end())
            return;
        const std::uint64_t slotKey = pending->second;
        slotsByRead.erase(pending);
        const auto unread = unreadSlots.find(slotKey);
        if (unread == unreadSlots.end())
            FailContract("A Visual2D image read finished for a slot that does not wait for one.");
        // The read is over whatever the upload does: a lost device throws out of it, and the slot must not be left
        // waiting for a read nobody has (ImageStatus then gives UploadCutShortReason).
        unread->second.read.reset();

        const ImageResource resource = ResourceOf(slotKey);
        std::optional<std::string> failure;
        if (std::string* const reason = std::get_if<std::string>(&finished.image))
            failure = std::move(*reason);
        else
            failure = TextureRenderingBackend::FillTexture(meshRendering->Textures(),
                imagePages[resource.pageIndex].textures, resource.textureIndex,
                std::get<D3D12Detail::DecodedImage>(finished.image));
        if (failure)
        {
            unread->second.failure = std::move(*failure);
            ReportUnreadImage(unread->second);
            return;
        }
        for (const std::uint64_t handle : unread->second.handles)
            if (const auto live = imagesByHandle.find(handle); live != imagesByHandle.end())
                live->second.drawable = true;
        unreadSlots.erase(unread);
    }

    // One line while planes go without a render target; the next one comes after a frame that had a target for
    // every plane. Nothing else tells the plane's owner, who just submits it.
    void ReportPlaneWithoutTarget(const std::string& reason)
    {
        planeWithoutTarget = true;
        if (planeWithoutTargetReported)
            return;
        planeWithoutTargetReported = true;
        diagnostics->OnEngineRecord("Visual2D plane has no render target, its Canvas is not drawn: " + reason);
    }

    // A new frame: the planes are counted again, and the state the record line stands for is over when the last
    // frame went by without it.
    void BeginPlanes() noexcept
    {
        planeDrawingCount = 0;
        if (!planeWithoutTarget)
            planeWithoutTargetReported = false;
        planeWithoutTarget = false;
    }

    // One line for an image that failed after its handle was given: nothing else tells its holder, who just draws.
    void ReportUnreadImage(const UnreadSlot& unread) const
    {
        std::string line = "Visual2D image not read, it is not drawn: ";
        if (!unread.handles.empty())
            if (const auto live = imagesByHandle.find(unread.handles.front());
                live != imagesByHandle.end() && live->second.fileKey)
            {
                line += AsciiText(live->second.fileKey->path) + ": ";
            }
        diagnostics->OnEngineRecord(line + unread.failure);
    }

    // How far the image is (Visual2DRenderSystem::ImageStatus).
    [[nodiscard]] ImagePreparationStatus ImageStatus(const ImageHandle image) const
    {
        const auto found = imagesByHandle.find(image.value);
        if (!image || found == imagesByHandle.end())
            return std::string("The image is not registered.");
        if (found->second.drawable)
            return ImagePreparation::Ready;
        const auto unread = unreadSlots.find(SlotKey(found->second.slot));
        if (unread == unreadSlots.end() || unread->second.read)
            return ImagePreparation::Pending;
        if (unread->second.failure.empty())
            return std::string(UploadCutShortReason);
        return unread->second.failure;
    }

    // Gives up the kept images of a path (its cache key) whose file changed or is gone. Only a kept path asks the
    // file system, once; a live image stays what its holders see.
    void DropOutdatedImages(const std::wstring_view path, const std::filesystem::path& file) noexcept
    {
        if (!releasedImages.HoldsPath(path))
            return;
        const std::optional<ImageFileStamp> now = ReadImageFileStamp(file);
        while (const std::optional<ReleasedImageCache::Entry> outdated = releasedImages.TakeStale(path, now))
            RetireSlot(ResourceOf(outdated->slot), fileSlots, outdated->reusableAt);
    }

    // The kept image that answers the request: its own step, or another that covers it.
    [[nodiscard]] std::optional<ReleasedImageCache::Entry> TakeKeptImage(const FileImageKey& key) noexcept
    {
        std::optional<ReleasedImageCache::Entry> kept = releasedImages.Take(key.path, key.step);
        return kept ? std::move(kept) : releasedImages.TakeCovering(key.path, key.step);
    }

    // Whether the next page would take one of the last descriptor blocks. Pages never give theirs back, and glyph
    // atlases, meshes and pixel images need some too, so kept images make room before it comes to that.
    [[nodiscard]] static bool DescriptorBlocksLow(const TextureManager& textures) noexcept
    {
        const TextureDescriptorUsage usage = textures.DescriptorUsage();
        return usage.blocksInUse + ReservedDescriptorBlocks >= usage.blockCapacity;
    }

    // The oldest kept image whose frames the GPU has finished gives its slot to the next file image.
    void FreeOldestKeptSlot()
    {
        const std::uint64_t completed = frameFence->CompletedValue();
        if (const std::optional<ReleasedImageCache::Entry> oldest = releasedImages.TakeOldestReusable(completed))
            fileSlots.free.push_back(ResourceOf(oldest->slot));
    }

    // Gives the key a new handle on the slot. readStep is the step the slot's texture was read at; it counts for the
    // slot's first handle and is ignored for a slot another live handle lends.
    [[nodiscard]] ImageHandle RememberFileImage(const FileImageKey& cacheKey, const ImageResource resource,
                                                const std::uint32_t readStep)
    {
        const std::uint64_t handleValue = nextImageHandle++;
        imageHandlesByPath[cacheKey.path].emplace(cacheKey.step, handleValue);
        // A slot that still waits for its texture (this request's, or a covering one's) lends it when it comes.
        const auto unread = unreadSlots.find(SlotKey(resource));
        imagesByHandle.emplace(handleValue, LiveImage{resource, cacheKey, unread == unreadSlots.end()});
        if (unread != unreadSlots.end())
            unread->second.handles.push_back(handleValue);
        FileSlotUse& use = fileSlotUses[SlotKey(resource)];
        if (use.users == 0)
            use.readStep = readStep;
        ++use.users;
        return ImageHandle{handleValue};
    }

    [[nodiscard]] static std::uint64_t SlotKey(const ImageResource resource) noexcept
    {
        return (static_cast<std::uint64_t>(resource.pageIndex) << 32) | resource.textureIndex;
    }

    [[nodiscard]] static ImageResource ResourceOf(const std::uint64_t slotKey) noexcept
    {
        return {static_cast<std::uint32_t>(slotKey >> 32), static_cast<std::uint32_t>(slotKey)};
    }

    // The live image read for exactly this path and step: the same request returns the same handle.
    [[nodiscard]] std::optional<std::uint64_t> HeldImage(const FileImageKey& key) const
    {
        const auto path = imageHandlesByPath.find(key.path);
        if (path == imageHandlesByPath.end())
            return std::nullopt;
        const auto exact = path->second.find(key.step);
        if (exact == path->second.end())
            return std::nullopt;
        return exact->second;
    }

    [[nodiscard]] SlotFill FillOf(const ImageResource slot) const
    {
        const auto unread = unreadSlots.find(SlotKey(slot));
        if (unread == unreadSlots.end())
            return SlotFill::Filled;
        return unread->second.read ? SlotFill::BeingRead : SlotFill::Failed;
    }

    // The slot of a live image of the path that serves the step (ImageStepCovers), judged by the step the slot was
    // read at, whichever handle (its reader's or a borrower's) still holds it. Only slots in the asked state count:
    // a slot whose read failed lends nothing, so the step reads the file itself. Prefers the smallest read step and
    // the file-size read (step 0) last, so the slot kept alive for the request is no larger than it needs. Empty
    // when no such slot serves the step.
    [[nodiscard]] std::optional<ImageResource> CoveringSlot(const FileImageKey& key, const SlotFill fill) const
    {
        const auto path = imageHandlesByPath.find(key.path);
        if (path == imageHandlesByPath.end())
            return std::nullopt;
        std::optional<ImageResource> smallest;
        std::uint32_t smallestStep = 0;
        std::optional<ImageResource> fileSize;
        for (const auto& entry : path->second)
        {
            const auto live = imagesByHandle.find(entry.second);
            if (live == imagesByHandle.end())
                continue;
            const ImageResource slot = live->second.slot;
            const auto use = fileSlotUses.find(SlotKey(slot));
            if (use == fileSlotUses.end())
                continue;
            const std::uint32_t readStep = use->second.readStep;
            const bool reduced = imagePages[slot.pageIndex].textures->Info(slot.textureIndex).reduced;
            if (FillOf(slot) != fill || !ImageStepCovers(readStep, reduced, key.step))
                continue;
            if (readStep == 0)
                fileSize = slot;
            else if (!smallest || readStep < smallestStep)
            {
                smallest = slot;
                smallestStep = readStep;
            }
        }
        return smallest ? smallest : fileSize;
    }

    // Drops one file handle's use of its slot: the step the slot was read at when no handle uses it any more,
    // nothing while another still does. Every live file handle has its use (RememberFileImage).
    [[nodiscard]] std::optional<std::uint32_t> DropFileSlotUser(const ImageResource resource) noexcept
    {
        const auto use = fileSlotUses.find(SlotKey(resource));
        if (use == fileSlotUses.end() || --use->second.users != 0)
            return std::nullopt;
        const std::uint32_t readStep = use->second.readStep;
        fileSlotUses.erase(use);
        return readStep;
    }

    // The slots whose last frame the GPU has finished are free again. Asked when a slot is wanted, so they come back
    // also while nothing is rendered (a minimized window).
    void ReclaimRetiredSlots(ImageSlotPool& pool) const noexcept
    {
        if (!pool.HasRetired())
            return;
        const std::uint64_t completed = frameFence->CompletedValue();
        while (pool.HasRetired() && pool.OldestRetired().reusableAt <= completed)
            pool.ReclaimOldest();
    }

    [[nodiscard]] std::variant<ImageHandle, std::string> CreatePixelImage(
        const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
    {
        if (!initialized || meshRendering == nullptr)
            FailContract("Creating a pixel image requires an initialized renderer.");
        // The pixels are the caller's computed image (a waveform, a graph): a size that does not fit is a reason.
        const std::uint64_t byteCount = static_cast<std::uint64_t>(width) * height * 4;
        const bool sized = std::min(width, height) > 0 && std::max(width, height) <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
        if (!sized || rgba8.size() != byteCount)
            return std::string("A pixel image needs sides of 1..16384 and exactly width * height * 4 RGBA8 bytes.");
        ReclaimRetiredSlots(pixelSlots);
        TextureManager& textures = meshRendering->Textures();
        ImageResource resource{};
        if (!pixelSlots.free.empty())
        {
            resource = pixelSlots.free.back();
            textures.ReplaceTexture(imagePages[resource.pageIndex].textures, resource.textureIndex, width, height, rgba8);
            pixelSlots.free.pop_back();
        }
        else
        {
            std::size_t allocated = 0;
            std::optional<std::size_t> open;
            for (std::size_t page = 0; page < imagePages.size(); ++page)
            {
                if (!imagePages[page].pixels)
                    continue;
                const std::size_t size = imagePages[page].textures->Size();
                allocated += size;
                if (size < MaxTexturesPerSet)
                    open = page;
            }
            if (allocated >= MaxPixelImages)
                return std::string("All pixel image slots are in use or waiting for their frames.");
            if (open)
            {
                ImagePage& page = imagePages[*open];
                // A slot of an open page takes no descriptor block, so this cannot return a reason.
                page.textures =
                    std::get<TextureSetHandle>(textures.TryAppendTexture(page.textures, width, height, rgba8));
                resource = {static_cast<std::uint32_t>(*open), static_cast<std::uint32_t>(page.textures->Size() - 1)};
            }
            else
            {
                // A new page needs a descriptor block; while none is free its reason is this image's.
                std::variant<TextureSetHandle, std::string> created =
                    textures.TryCreateTextureSet(width, height, rgba8);
                if (std::string* const failure = std::get_if<std::string>(&created))
                    return std::move(*failure);
                imagePages.push_back({std::get<TextureSetHandle>(std::move(created)), true});
                resource = {static_cast<std::uint32_t>(imagePages.size() - 1), 0};
            }
            pixelSlots.AddSlot();
        }
        const std::uint64_t handleValue = nextImageHandle++;
        imagesByHandle.emplace(handleValue, LiveImage{resource, std::nullopt});
        return ImageHandle{handleValue};
    }

    [[nodiscard]] std::variant<ImageHandle, std::string> CreateCanvasImage(
        const Visual2DCanvas& canvas, const std::uint32_t width, const std::uint32_t height)
    {
        if (!initialized || meshRendering == nullptr)
            FailContract("Creating a canvas image requires an initialized renderer.");
        // The size follows the caller's window and layout: one that no texture has is a reason.
        const bool sized = std::min(width, height) > 0 && std::max(width, height) <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
        if (!sized)
            return std::string("A canvas image needs sides of 1..16384.");
        ReclaimCanvasPages();
        std::variant<RenderTargetTextureHandle, std::string> made =
            meshRendering->Textures().CreateRenderTargetTexture(width, height);
        if (std::string* const failure = std::get_if<std::string>(&made))
            return std::move(*failure);
        ImagePage page;
        page.canvas = std::get<RenderTargetTextureHandle>(std::move(made));
        page.textures = page.canvas->Textures();
        UndrawnCanvasImage undrawn;
        undrawn.logicalSize = canvas.LogicalSize();
        canvas.CollectDrawList(undrawn.commands);
        if (canvasSlots.free.empty())
        {
            canvasSlots.AddSlot();
            imagePages.emplace_back();
            canvasSlots.free.push_back({static_cast<std::uint32_t>(imagePages.size() - 1), 0});
        }
        const ImageResource resource = canvasSlots.free.back();
        undrawn.pageIndex = resource.pageIndex;
        undrawnCanvasImages.push_back(std::move(undrawn));
        canvasSlots.free.pop_back();
        imagePages[resource.pageIndex] = std::move(page);
        const std::uint64_t handleValue = nextImageHandle++;
        imagesByHandle.emplace(handleValue, LiveImage{resource, std::nullopt});
        return ImageHandle{handleValue};
    }

    // The textures of the canvas images whose last frame the GPU has finished go.
    void ReclaimCanvasPages() noexcept
    {
        if (!canvasSlots.HasRetired())
            return;
        ReclaimRetiredSlots(canvasSlots);
        for (const ImageResource slot : canvasSlots.free)
            imagePages[slot.pageIndex] = {};
    }

    void ReleaseImage(const ImageHandle image) noexcept
    {
        if (!image)
            return;
        const auto found = imagesByHandle.find(image.value);
        if (found == imagesByHandle.end())
            return;
        // The frame now being built and those before it may still sample the slot; a later one cannot name the image.
        const ImageResource resource = found->second.slot;
        const std::uint64_t reusableAt = frameFence->LastUseValue();
        std::optional<FileImageKey> fileKey = std::move(found->second.fileKey);
        imagesByHandle.erase(found);
        if (imagePages[resource.pageIndex].canvas)
        {
            // A picture nobody will see needs no drawing.
            std::erase_if(undrawnCanvasImages, [resource](const UndrawnCanvasImage& undrawn) {
                return undrawn.pageIndex == resource.pageIndex;
            });
            RetireSlot(resource, canvasSlots, reusableAt);
            return;
        }
        if (!fileKey)
        {
            RetireSlot(resource, pixelSlots, reusableAt);
            return;
        }
        // The path gets a new handle at this step after this.
        ForgetFileImage(*fileKey);
        const auto unread = unreadSlots.find(SlotKey(resource));
        if (unread != unreadSlots.end())
            std::erase(unread->second.handles, image.value);
        // A file slot that another step's handle still uses stays (it lent the slot, CoveringSlot).
        const std::optional<std::uint32_t> readStep = DropFileSlotUser(resource);
        if (!readStep)
            return;
        // A slot without its texture has nothing to keep: its read, if it still runs, is not needed any more.
        if (unread != unreadSlots.end())
        {
            if (unread->second.read)
            {
                imageReads->Cancel(*unread->second.read);
                slotsByRead.erase(*unread->second.read);
            }
            unreadSlots.erase(unread);
            RetireSlot(resource, fileSlots, reusableAt);
            return;
        }
        if (!KeepImage(resource, std::move(fileKey->path), *readStep, reusableAt))
            RetireSlot(resource, fileSlots, reusableAt);
    }

    // Keeps the texture of a file slot nobody uses any more for the next load of its path, and gives up the oldest
    // ones over the limits. False when it is not kept.
    [[nodiscard]] bool KeepImage(const ImageResource resource, std::wstring path, const std::uint32_t readStep,
                                 const std::uint64_t reusableAt) noexcept
    {
        const TextureInfo& info = imagePages[resource.pageIndex].textures->Info(resource.textureIndex);
        if (!info.fileStamp)
            return false;
        ReleasedImageCache::Entry entry{std::move(path), readStep, info.reduced, SlotKey(resource), TextureBytes(info),
                                        reusableAt, *info.fileStamp};
        if (!releasedImages.Keep(std::move(entry)))
            return false;
        while (const std::optional<ReleasedImageCache::Entry> evicted = releasedImages.TakeEvicted())
            RetireSlot(ResourceOf(evicted->slot), fileSlots, evicted->reusableAt);
        return true;
    }

    void ForgetFileImage(const FileImageKey& key) noexcept
    {
        const auto path = imageHandlesByPath.find(key.path);
        if (path == imageHandlesByPath.end())
            return;
        path->second.erase(key.step);
        if (path->second.empty())
            imageHandlesByPath.erase(path);
    }

    // The slot is free for another image once the frame fence completes reusableAt. The pool gives slots back in the
    // order they came, so one that waited in releasedImages may come back a little later than it could.
    void RetireSlot(const ImageResource resource, ImageSlotPool& pool, const std::uint64_t reusableAt) noexcept
    {
        D3D12Detail::RecordFrameNote(frameDraws, "image slot retired (page, slot)", resource.pageIndex, resource.textureIndex);
        pool.Retire({resource.pageIndex, resource.textureIndex, reusableAt});
    }

    [[nodiscard]] std::optional<Size> GetImageSize(
        const ImageHandle image) const noexcept
    {
        const auto found = imagesByHandle.find(image.value);
        if (!image || found == imagesByHandle.end())
        {
            return std::nullopt;
        }

        const ImageResource& resource = found->second.slot;
        const TextureInfo& info = imagePages[resource.pageIndex].textures->
            Info(resource.textureIndex);
        return Size{
            static_cast<float>(info.width),
            static_cast<float>(info.height)};
    }

    void CreateScreenPipeline(
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline,
        const DXGI_FORMAT depthStencilFormat,
        const D3D12_COMPARISON_FUNC depthComparison,
        ComPtr<ID3D12PipelineState>& state)
    {
        pipeline.DepthStencilState.DepthEnable = TRUE;
        pipeline.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        pipeline.DepthStencilState.DepthFunc = depthComparison;
        pipeline.DSVFormat = depthStencilFormat;
        D3D12Detail::ThrowIfFailed(
            device->CreateGraphicsPipelineState(
                &pipeline,
                IID_PPV_ARGS(state.ReleaseAndGetAddressOf())),
            "Create screen Canvas pipeline");
    }

    void CreateRectanglePipeline(const DXGI_FORMAT depthStencilFormat)
    {
        std::array<D3D12_ROOT_PARAMETER, 2> parameters{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[0].Descriptor.ShaderRegister = 0;
        parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        parameters[1].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[1].Constants.ShaderRegister = 0;
        parameters[1].Constants.Num32BitValues = 2;
        parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

        D3D12_ROOT_SIGNATURE_DESC root{};
        root.NumParameters = static_cast<UINT>(parameters.size());
        root.pParameters = parameters.data();
        root.Flags =
            D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
            D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
            D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;

        const ComPtr<ID3DBlob> serialized = D3D12Detail::SerializeRootSignature(
            root, "UI rectangle root signature failed: ", "No root-signature diagnostics were returned.");
        D3D12Detail::ThrowIfFailed(
            device->CreateRootSignature(
                0,
                serialized->GetBufferPointer(),
                serialized->GetBufferSize(),
                IID_PPV_ARGS(
                    rectangleRootSignature.ReleaseAndGetAddressOf())),
            "Create UI rectangle root signature");

        const ComPtr<ID3DBlob> vertexShader = CompileShader(
            BuiltInShader::Visual2DRectangle,
            "VSMain",
            "vs_5_1");
        const ComPtr<ID3DBlob> pixelShader = CompileShader(
            BuiltInShader::Visual2DRectangle,
            "PSMain",
            "ps_5_1");
        const D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline =
            MakeTexturePassPipelineDescription(*rectangleRootSignature.Get(), *vertexShader.Get(), *pixelShader.Get());
        D3D12Detail::ThrowIfFailed(
            device->CreateGraphicsPipelineState(
                &pipeline,
                IID_PPV_ARGS(rectanglePipeline.ReleaseAndGetAddressOf())),
            "Create UI rectangle pipeline");
        CreateScreenPipeline(
            pipeline, depthStencilFormat, D3D12_COMPARISON_FUNC_LESS, screenRectanglePipeline);
    }

    void CreateVisualPipeline(const DXGI_FORMAT depthStencilFormat)
    {
        D3D12_DESCRIPTOR_RANGE textureRange{};
        textureRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        textureRange.NumDescriptors = MaxTexturesPerSet;
        textureRange.BaseShaderRegister = 0;
        textureRange.OffsetInDescriptorsFromTableStart = 0;

        std::array<D3D12_ROOT_PARAMETER, 3> parameters{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[0].Descriptor.ShaderRegister = 0;
        parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        parameters[1].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[1].Constants.ShaderRegister = 0;
        parameters[1].Constants.Num32BitValues = 2;
        parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        parameters[2].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[2].DescriptorTable.NumDescriptorRanges = 1;
        parameters[2].DescriptorTable.pDescriptorRanges = &textureRange;
        parameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.BorderColor =
            D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
        sampler.MinLOD = 0.0F;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC root{};
        root.NumParameters = static_cast<UINT>(parameters.size());
        root.pParameters = parameters.data();
        root.NumStaticSamplers = 1;
        root.pStaticSamplers = &sampler;
        root.Flags =
            D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
            D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
            D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;

        const ComPtr<ID3DBlob> serialized = D3D12Detail::SerializeRootSignature(
            root, "Visual2D image root signature failed: ", "No root-signature diagnostics were returned.");
        D3D12Detail::ThrowIfFailed(
            device->CreateRootSignature(
                0,
                serialized->GetBufferPointer(),
                serialized->GetBufferSize(),
                IID_PPV_ARGS(visualRootSignature.ReleaseAndGetAddressOf())),
            "Create Visual2D image root signature");

        const ComPtr<ID3DBlob> vertexShader = CompileShader(
            BuiltInShader::Visual2DRectangle,
            "ImageVSMain",
            "vs_5_1");
        const ComPtr<ID3DBlob> pixelShader = CompileShader(
            BuiltInShader::Visual2DRectangle,
            "ImagePSMain",
            "ps_5_1");
        const D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline =
            MakeTexturePassPipelineDescription(*visualRootSignature.Get(), *vertexShader.Get(), *pixelShader.Get());
        D3D12Detail::ThrowIfFailed(
            device->CreateGraphicsPipelineState(
                &pipeline,
                IID_PPV_ARGS(visualPipeline.ReleaseAndGetAddressOf())),
            "Create Visual2D image pipeline");
        CreateScreenPipeline(
            pipeline, depthStencilFormat, D3D12_COMPARISON_FUNC_LESS_EQUAL, screenImagePipeline);
    }

    [[nodiscard]] FrameBufferPage& AllocateUploadRange(
        FrameUploadArena& arena,
        const std::uint64_t renderIndex,
        const std::size_t required,
        const std::size_t instanceSize,
        const char* operation,
        std::size_t& firstInstance)
    {
        if (arena.renderIndex != renderIndex)
        {
            arena.renderIndex = renderIndex;
            for (FrameBufferPage& page : arena.pages)
            {
                page.used = 0;
            }
        }

        for (FrameBufferPage& page : arena.pages)
        {
            if (page.capacity - page.used >= required)
            {
                firstInstance = page.used;
                page.used += required;
                return page;
            }
        }

        std::size_t capacity = 64;
        while (capacity < required)
        {
            capacity *= 2;
        }
        D3D12_HEAP_PROPERTIES uploadHeap{};
        uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
        const D3D12_RESOURCE_DESC description = BufferDescription(
            capacity * instanceSize);
        FrameBufferPage page{};
        ComPtr<ID3D12Resource> resource;
        D3D12Detail::ThrowIfFailed(
            device->CreateCommittedResource(
                &uploadHeap,
                D3D12_HEAP_FLAG_NONE,
                &description,
                D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr,
                IID_PPV_ARGS(resource.ReleaseAndGetAddressOf())),
            operation);
        D3D12Detail::SetDebugName(*resource.Get(), L"Visual2D upload page");
        D3D12Detail::RecordFrameNote(frameDraws, "visual 2D instance page created (bytes, address)",
            capacity * instanceSize, resource->GetGPUVirtualAddress());
        page.buffer = D3D12Detail::MappedBuffer(std::move(resource), nullptr, "Map Visual2D upload arena page");
        page.capacity = capacity;
        page.used = required;
        firstInstance = 0;
        arena.pages.push_back(std::move(page));
        return arena.pages.back();
    }

    void DrawRectangles(
        const CanvasTarget& target,
        const std::vector<RectangleInstance>& rectangles)
    {
        if (rectangles.empty())
        {
            return;
        }
        auto& bindings = target.bindings;
        auto& commandList = bindings.Commands();
        std::size_t firstInstance = 0;
        const FrameBufferPage& page = AllocateUploadRange(
            rectangleArenas[target.frameIndex],
            target.renderIndex,
            rectangles.size(),
            sizeof(RectangleInstance),
            "Create Visual2D rectangle upload arena page",
            firstInstance);
        const std::span<std::byte> written = page.buffer.Data().subspan(
            firstInstance * sizeof(RectangleInstance), rectangles.size() * sizeof(RectangleInstance));
        std::memcpy(written.data(), rectangles.data(), written.size());

        bindings.RootSignature(*rectangleRootSignature.Get());
        bindings.Pipeline(*target.policy.rectanglePipeline.Get());
        bindings.Topology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commandList.SetGraphicsRootShaderResourceView(
            0,
            page.buffer.Resource()->GetGPUVirtualAddress() +
                firstInstance * sizeof(RectangleInstance));
        const std::array constants{
            std::bit_cast<std::uint32_t>(static_cast<float>(target.width)),
            std::bit_cast<std::uint32_t>(static_cast<float>(target.height))};
        commandList.SetGraphicsRoot32BitConstants(
            1,
            static_cast<UINT>(constants.size()),
            constants.data(),
            0);
        D3D12Detail::MarkGpuDraw(frameDraws);
        commandList.DrawInstanced(
            6,
            static_cast<UINT>(rectangles.size()),
            0,
            0);
        D3D12Detail::CountDraw(frameDraws);
        D3D12Detail::RecordDraw(frameDraws, {
            D3D12Detail::RecordedDrawKind::Rectangles,
            D3D12Detail::RecordedTarget{target.policy.screen, target.width, target.height},
            static_cast<std::uint32_t>(rectangles.size()),
            sizeof(RectangleInstance),
            page.buffer.Resource()->GetGPUVirtualAddress() + firstInstance * sizeof(RectangleInstance),
            page.capacity * sizeof(RectangleInstance),
            std::nullopt,
            written});
    }

    void DrawVisuals(
        const CanvasTarget& target,
        const TextureSetHandle& textures,
        const std::vector<VisualInstance>& visuals)
    {
        if (visuals.empty() || textures == nullptr)
        {
            return;
        }
        auto& bindings = target.bindings;
        auto& commandList = bindings.Commands();
        std::size_t firstInstance = 0;
        const FrameBufferPage& page = AllocateUploadRange(
            visualArenas[target.frameIndex],
            target.renderIndex,
            visuals.size(),
            sizeof(VisualInstance),
            "Create Visual2D image upload arena page",
            firstInstance);
        const std::span<std::byte> written =
            page.buffer.Data().subspan(firstInstance * sizeof(VisualInstance), visuals.size() * sizeof(VisualInstance));
        std::memcpy(written.data(), visuals.data(), written.size());

        // Images, glyphs and meshes share the texture heap, so it is bound once for the frame. Root
        // signature, pipeline and table reach the list only when they change from the previous batch.
        bindings.DescriptorHeap(*TextureRenderingBackend::DescriptorHeap(meshRendering->Textures()));
        bindings.RootSignature(*visualRootSignature.Get());
        bindings.Pipeline(*target.policy.imagePipeline.Get());
        bindings.Topology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commandList.SetGraphicsRootShaderResourceView(
            0,
            page.buffer.Resource()->GetGPUVirtualAddress() +
                firstInstance * sizeof(VisualInstance));
        const std::array constants{
            std::bit_cast<std::uint32_t>(static_cast<float>(target.width)),
            std::bit_cast<std::uint32_t>(static_cast<float>(target.height))};
        commandList.SetGraphicsRoot32BitConstants(
            1,
            static_cast<UINT>(constants.size()),
            constants.data(),
            0);
        bindings.Table(2, TextureRenderingBackend::GpuDescriptorStart(meshRendering->Textures(), textures));
        D3D12Detail::MarkGpuDraw(frameDraws);
        commandList.DrawInstanced(
            6,
            static_cast<UINT>(visuals.size()),
            0,
            0);
        D3D12Detail::CountDraw(frameDraws);
        D3D12Detail::RecordDraw(frameDraws, {
            D3D12Detail::RecordedDrawKind::Images,
            D3D12Detail::RecordedTarget{target.policy.screen, target.width, target.height},
            static_cast<std::uint32_t>(visuals.size()),
            sizeof(VisualInstance),
            page.buffer.Resource()->GetGPUVirtualAddress() + firstInstance * sizeof(VisualInstance),
            page.capacity * sizeof(VisualInstance),
            TextureRenderingBackend::GpuDescriptorStart(meshRendering->Textures(), textures).ptr,
            written});
    }

    void RecordCanvases(
        const CanvasTarget& target,
        const std::span<const CanvasDrawing> canvases)
    {
        // Whatever a throwing pass collected is dropped rather than drawn by the next one.
        struct BatchReset
        {
            CanvasBatch& batch;
            ~BatchReset()
            {
                batch.Clear();
            }
        } const reset{pendingBatch};

        // Preserve the submitted Canvas order and each tree paint sequence.
        PruneTextCaches(target.renderIndex);
        for (const auto& canvas : canvases)
        {
            RecordCanvas(target, canvas);
        }
        FlushBatch(target);
    }

    void RecordCanvas(const CanvasTarget& target, const CanvasDrawing& canvas)
    {
        const bool screen = target.policy.screen;
        const Size size = canvas.logicalSize;
        const float scaleX = canvas.scaleX;
        const float scaleY = canvas.scaleY;
        const Point center{
            canvas.origin.x + size.width * scaleX * 0.5F,
            canvas.origin.y + size.height * scaleY * 0.5F};
        const auto pixelScale = DirectX::XMMatrixScaling(
            scaleX, -scaleY, target.flattenDepth ? 0.0F : 0.0001F);
        // Screen primitives test against the world at their existing
        // depths. Canvas overlap is resolved by paint order.
        const float canvasFarDepth = screen
            ? ScreenUiDepthRange -
                static_cast<float>(std::min(canvas.zOrder, MaximumScreenCanvasZOrder)) * ScreenVisual2DCanvasDepthBand
            : 0.0F;
        const float depthStep = screen
            ? ScreenVisual2DCanvasDepthBand / static_cast<float>(DrawPrimitiveCount(canvas.commands) + 1)
            : 0.0F;
        std::size_t primitiveIndex = 0;
        ForEachDrawPrimitive(canvas.commands, [&](const DrawPacket& packet)
        {
            const float depth = canvasFarDepth - depthStep * static_cast<float>(++primitiveIndex);
            if (packet.bounds.width <= 0.0F || packet.bounds.height <= 0.0F)
            {
                return;
            }
            PrimitivePlacement placed{scaleX, scaleY, canvas.textScale, center, depth,
                ToPixelClipRect(packet.clipBounds, size, scaleX, scaleY,
                    canvas.origin, static_cast<float>(target.width), static_cast<float>(target.height)),
                {}};
            if (screen && IsClippedOut(packet, placed))
            {
                return;
            }
            placed.localToPixels = NativeMath::StoreFloat4x4(
                NativeMath::LoadFloat4x4(packet.nodeTransform) * pixelScale);
            std::visit(Overloaded{
                [&](const RectanglePacket& rectangle) { AddRectangle(target, packet, rectangle, placed); },
                [&](const ImagePacket& image) { AddImage(target, packet, image, placed); },
                [&](const TextPacket& text) { AddText(target, packet, text, placed); },
                // ForEachDrawPrimitive expands a batch into its rectangles.
                [](const RectangleBatchPacket&) {}},
                packet.content);
        });
    }

    // A screen row that its clip hides entirely; skipped before its text is shaped.
    [[nodiscard]] bool IsClippedOut(const DrawPacket& packet, const PrimitivePlacement& placed) noexcept
    {
        const auto logical = TransformBounds(packet.bounds, packet.nodeTransform);
        const float left = placed.center.x + logical.x * placed.scaleX;
        const float top = placed.center.y - (logical.y + logical.height) * placed.scaleY;
        const Float4& clip = placed.clip;
        const bool clippedX = left >= clip.z || left + logical.width * placed.scaleX <= clip.x;
        const bool clippedY = top >= clip.w || top + logical.height * placed.scaleY <= clip.y;
        return clippedX || clippedY;
    }

    // The primitive's transform to target pixels, at its depth.
    [[nodiscard]] static Float4x4 PlacedTransform(const PrimitivePlacement& placed) noexcept
    {
        return NativeMath::StoreFloat4x4(
            NativeMath::LoadFloat4x4(placed.localToPixels) *
            DirectX::XMMatrixTranslation(placed.center.x, placed.center.y, placed.depth));
    }

    [[nodiscard]] static float CornerRadius(const float requested, const Rect bounds) noexcept
    {
        return std::min(requested, std::min(bounds.width, bounds.height) * 0.5F);
    }

    void AddRectangle(const CanvasTarget& target, const DrawPacket& packet, const RectanglePacket& rectangle,
                      const PrimitivePlacement& placed)
    {
        const Rect bounds = packet.bounds;
        StartRectangleBatch(target);
        pendingBatch.rectangles.push_back({{bounds.x, bounds.y, bounds.width, bounds.height}, ToFloat4(packet.color),
            PlacedTransform(placed), placed.clip, {0.0F, 0.0F, bounds.width, bounds.height},
            CornerRadius(rectangle.cornerRadius, bounds)});
    }

    // The quad an image is drawn as and its transform: bounds as they are, or for a turned image the quad before the
    // turn (an odd turn swaps its sides) rotated about the bounds' centre. The canvas is Y-up, so a clockwise turn on
    // screen is a negative angle.
    struct TurnedQuad
    {
        Rect bounds;
        Float4x4 transform;
    };
    [[nodiscard]] static TurnedQuad TurnedImage(const Rect bounds, const std::uint8_t quarterTurns,
                                                const PrimitivePlacement& placed) noexcept
    {
        constexpr unsigned TurnsPerCircle = 4;
        const unsigned turns = quarterTurns % TurnsPerCircle;
        if (turns == 0)
            return {bounds, PlacedTransform(placed)};
        const float centerX = bounds.x + bounds.width * 0.5F, centerY = bounds.y + bounds.height * 0.5F;
        const bool sideways = turns % 2 == 1;
        const float width = sideways ? bounds.height : bounds.width, height = sideways ? bounds.width : bounds.height;
        const auto turn = DirectX::XMMatrixTranslation(-centerX, -centerY, 0.0F) *
                          DirectX::XMMatrixRotationZ(-DirectX::XM_PIDIV2 * static_cast<float>(turns)) *
                          DirectX::XMMatrixTranslation(centerX, centerY, 0.0F);
        return {{centerX - width * 0.5F, centerY - height * 0.5F, width, height},
                NativeMath::StoreFloat4x4(turn * NativeMath::LoadFloat4x4(PlacedTransform(placed)))};
    }

    // An image whose handle is unknown or released draws nothing; such a draw is counted (UnknownImageDraws). So
    // does one whose texture is not there yet or was not read, which is no bug and not counted.
    void AddImage(const CanvasTarget& target, const DrawPacket& packet, const ImagePacket& image,
                  const PrimitivePlacement& placed)
    {
        const auto found = imagesByHandle.find(image.image.value);
        if (found == imagesByHandle.end())
        {
            if (image.image)
                ++unknownImageDraws;
            return;
        }
        if (!found->second.drawable)
            return;
        const auto [bounds, transform] = TurnedImage(packet.bounds, image.quarterTurns, placed);
        StartImageBatch(target, found->second.slot.pageIndex);
        pendingBatch.images.push_back({{bounds.x, bounds.y, bounds.width, bounds.height}, ToFloat4(packet.color),
            transform,
            {image.uvScale.x, -image.uvScale.y, image.uvOffset.x, image.uvOffset.y + image.uvScale.y},
            placed.clip, {0.0F, 0.0F, bounds.width, bounds.height}, CornerRadius(image.cornerRadius, bounds),
            found->second.slot.textureIndex, image.duotone ? Pack(*image.duotone) : PackedDuotone{},
            imagePages[found->second.slot.pageIndex].canvas ? 1U : 0U});
    }

    void AddText(const CanvasTarget& target, const DrawPacket& packet, const TextPacket& text,
                 const PrimitivePlacement& placed)
    {
        if (!text.text)
        {
            FailContract("A text packet requires content.");
        }
        StartTextBatch(target);
        const Rect bounds = packet.bounds;
        // The transform takes the text from its own pixels back to logical units and on to the target, so a window
        // of another size shows the same glyph images scaled.
        const auto [scaleX, scaleY] = placed.textScale;
        TextDrawCommand draw{};
        draw.positionPixels = {(bounds.x + text.textOffset.x) * scaleX,
            -(bounds.y + bounds.height + text.textOffset.y) * scaleY};
        draw.layoutSizePixels = {bounds.width * scaleX, bounds.height * scaleY};
        draw.depth = placed.depth;
        draw.transform = NativeMath::StoreFloat4x4(
            DirectX::XMMatrixScaling(1.0F / scaleX, -1.0F / scaleY, 1.0F) *
            NativeMath::LoadFloat4x4(placed.localToPixels) *
            DirectX::XMMatrixTranslation(placed.center.x, placed.center.y, 0.0F));
        draw.verticalAlignment = TextVerticalAlignment::Center;
        draw.style.fontSizePixels = text.text->fontSize * std::min(scaleX, scaleY);
        draw.style.color = ToFloat4(packet.color);
        draw.clipRectPixels = placed.clip;
        draw.measureCaretStops = text.measurement && text.measurement->caretStopsRequested;
        auto layout = (this->*target.policy.resolveText)(text.text, draw, target.renderIndex);
        if (!layout)
            return;
        if (text.measurement)
        {
            const Float2 size = layout->SizePixels();
            text.measurement->size = Size{size.x / scaleX, size.y / scaleY};
            PublishCaretStops(*layout, scaleX, *text.measurement);
        }
        pendingBatch.text.push_back({std::move(layout), std::move(draw)});
    }

    // Once for each measurement: a content change makes a new one, and a Canvas keeps one text scale.
    static void PublishCaretStops(const TextLayout& layout, const float scaleX, TextMeasurement& measurement)
    {
        if (!measurement.caretStopsRequested || !measurement.caretStops.empty())
            return;
        const std::span<const TextCaretStop> stops = layout.CaretStopsPixels();
        measurement.caretStops.reserve(stops.size());
        for (const TextCaretStop& stop : stops)
            measurement.caretStops.push_back({stop.index, stop.x / scaleX});
    }

    void StartRectangleBatch(const CanvasTarget& target)
    {
        if (!pendingBatch.images.empty() || !pendingBatch.text.empty())
        {
            FlushBatch(target);
        }
    }

    void StartImageBatch(const CanvasTarget& target, const std::uint32_t page)
    {
        const bool otherPage = !pendingBatch.images.empty() && pendingBatch.imagePage != page;
        if (otherPage || !pendingBatch.rectangles.empty() || !pendingBatch.text.empty())
        {
            FlushBatch(target);
        }
        pendingBatch.imagePage = page;
    }

    void StartTextBatch(const CanvasTarget& target)
    {
        if (!pendingBatch.rectangles.empty() || !pendingBatch.images.empty())
        {
            FlushBatch(target);
        }
    }

    // Draws the batch being collected, whichever kind it is, and empties it.
    void FlushBatch(const CanvasTarget& target)
    {
        if (!pendingBatch.rectangles.empty())
        {
            DrawRectangles(target, pendingBatch.rectangles);
            pendingBatch.rectangles.clear();
        }
        if (!pendingBatch.images.empty())
        {
            DrawVisuals(target, imagePages[pendingBatch.imagePage].textures, pendingBatch.images);
            pendingBatch.images.clear();
        }
        if (!pendingBatch.text.empty())
        {
            (this->*target.policy.drawText)(target);
            pendingBatch.text.clear();
        }
    }

    [[nodiscard]] TextLayoutHandle ResolveScreenText(const TextContentHandle& source, TextDrawCommand& command,
                                                     const std::uint64_t renderIndex)
    {
        return ResolveLayout(*screenTextRendering, screenText, source, command, renderIndex, *diagnostics);
    }

    [[nodiscard]] TextLayoutHandle ResolveTextureText(const TextContentHandle& source, TextDrawCommand& command,
                                                      const std::uint64_t renderIndex)
    {
        return ResolveLayout(textureTextRendering, textureText, source, command, renderIndex, *diagnostics);
    }

    void DrawScreenText(const CanvasTarget& target)
    {
        TextRenderingBackend::DrawCanvasBatch(
            *screenTextRendering,
            target.bindings, target.width, target.height, pendingBatch.text);
    }

    void DrawTextureText(const CanvasTarget& target)
    {
        TextRenderingBackend::BeginFrame(textureTextRendering, target.frameIndex, target.renderIndex);
        for (const auto& draw : pendingBatch.text)
        {
            textureTextRendering.Submit(draw.layout, draw.command);
        }
        TextRenderingBackend::Flush(textureTextRendering, target.bindings, target.width, target.height);
    }

    // Borrowed siblings and device: D3D12Renderer owns them and declares this system after them, so it is
    // destroyed (and shut down) first.
    // Borrowed: the run's diagnostic sink (EngineConfig) or D3D12Renderer's null sink, both of which outlive this.
    Borrowed<IEngineDiagnosticSink> diagnostics;
    Borrowed<MeshRenderSystem> meshRendering;
    Borrowed<TextRenderSystem> screenTextRendering;
    ID3D12Device* device{}; // Borrowed (a COM object), as above.
    GpuMeshHandle imageMesh;
    std::unordered_map<std::uint64_t, LiveImage> imagesByHandle;
    // Live file images by path key, then by the size step each was read at.
    std::unordered_map<std::wstring, std::map<std::uint32_t, std::uint64_t>> imageHandlesByPath;
    // Each file slot in use (SlotKey): the live file handles that use it (steps served by one image share its slot)
    // and the size step it was read at.
    std::unordered_map<std::uint64_t, FileSlotUse> fileSlotUses;
    std::vector<ImagePage> imagePages;
    std::optional<std::size_t> fileImagePage;
    ImageSlotPool pixelSlots;
    // Released slots of the file pages, which a later LoadImageFile fills before it appends.
    ImageSlotPool fileSlots;
    // The pages of released canvas images, one image a page.
    ImageSlotPool canvasSlots;
    // In the order they were made, so one that shows another is drawn after it.
    std::vector<UndrawnCanvasImage> undrawnCanvasImages;
    // File slots without a user whose textures are kept for the next load of their path. A slot is in use
    // (fileSlotUses), kept here, or in fileSlots.
    ReleasedImageCache releasedImages;
    // The file slots in use that have no texture yet or got none (SlotKey), and the slot each running read fills.
    std::unordered_map<std::uint64_t, UnreadSlot> unreadSlots;
    std::unordered_map<std::uint64_t, std::uint64_t> slotsByRead;
    // The worker that decodes file images; there between Initialize and Shutdown, which joins it.
    std::optional<D3D12Detail::ImageReadQueue> imageReads;
    std::uint64_t nextImageHandle{1};
    std::uint64_t unknownImageDraws{};
    // Drawn with screenTextRendering.
    TextPath screenText;
    TextRenderSystem textureTextRendering;
    // Drawn with textureTextRendering; declared after it, so its layouts and fonts go first.
    TextPath textureText;
    std::uint64_t textPruneIndex{};
    // Screen Canvas slots; the first screenCanvasCount hold this frame's submissions in submission order.
    std::vector<CanvasDrawing> screenCanvases;
    std::size_t screenCanvasCount{};
    // The packets of the plane or texture pass being recorded; empty between passes.
    CanvasDrawing textureDrawing;
    // The plane of each submission of the frame, in order. A plane whose target could not be made keeps its place
    // with an empty drawing, so the planes after it keep theirs.
    std::vector<PlaneDrawing> planeDrawings;
    std::size_t planeDrawingCount{};
    // A plane of this frame had no render target, and the record has its line for that (ReportPlaneWithoutTarget).
    bool planeWithoutTarget{};
    bool planeWithoutTargetReported{};
    D3D12Detail::PlaneWithoutTargetMark planeWithoutTargetMark;
    std::uint64_t screenRenderIndex{};
    ComPtr<ID3D12PipelineState> screenRectanglePipeline;
    ComPtr<ID3D12PipelineState> screenImagePipeline;
    ComPtr<ID3D12RootSignature> rectangleRootSignature;
    ComPtr<ID3D12PipelineState> rectanglePipeline;
    std::array<FrameUploadArena, D3D12Detail::FrameCount>
        rectangleArenas{};
    ComPtr<ID3D12RootSignature> visualRootSignature;
    ComPtr<ID3D12PipelineState> visualPipeline;
    std::array<FrameUploadArena, D3D12Detail::FrameCount> visualArenas{};
    std::array<FrameRenderTargetLifetime, D3D12Detail::FrameCount>
        renderTargetsInFlight{};
    // Lent by the renderer, which outlives this Visual2D renderer.
    D3D12Detail::FrameDrawRecorder* frameDraws{};
    // The same renderer's; held from Initialize to Shutdown.
    Borrowed<const D3D12Detail::FrameFence> frameFence;
    bool initialized{};
    CanvasBatch pendingBatch;
    const TargetPolicy screenTarget{
        true, screenRectanglePipeline, screenImagePipeline, &Impl::ResolveScreenText, &Impl::DrawScreenText};
    const TargetPolicy textureTarget{
        false, rectanglePipeline, visualPipeline, &Impl::ResolveTextureText, &Impl::DrawTextureText};
};

D3D12Visual2DRenderer::D3D12Visual2DRenderer(IEngineDiagnosticSink& diagnostics)
    : implementation_(std::make_unique<Impl>(diagnostics))
{
}

D3D12Visual2DRenderer::~D3D12Visual2DRenderer() = default;

void D3D12Visual2DRenderer::Initialize(
    MeshRenderSystem& meshRendering,
    TextRenderSystem& textRendering,
    const DXGI_FORMAT depthStencilFormat,
    D3D12Detail::FrameDrawRecorder* const frameDraws,
    const D3D12Detail::FrameFence& frameFence,
    const ReleasedImageLimits releasedImages)
{
    implementation_->Initialize(
        meshRendering, textRendering, depthStencilFormat, frameDraws, frameFence, releasedImages);
}

void D3D12Visual2DRenderer::Shutdown() noexcept
{
    implementation_->Shutdown();
}

std::variant<ImageHandle, std::string> D3D12Visual2DRenderer::LoadImageFile(
    const std::filesystem::path& path, const ImageFit fit)
{
    return implementation_->LoadImageFile(path, fit, {});
}

std::variant<ImageHandle, std::string> D3D12Visual2DRenderer::LoadImageFile(
    const std::filesystem::path& path, const ImageFit fit, const std::filesystem::path& fallback)
{
    return implementation_->LoadImageFile(path, fit, fallback);
}

ImagePreparationStatus D3D12Visual2DRenderer::ImageStatus(const ImageHandle image) const
{
    return implementation_->ImageStatus(image);
}

void D3D12Visual2DRenderer::FinishImageLoads()
{
    if (IsInitialized())
        implementation_->FinishImageLoads();
}

void D3D12Visual2DRenderer::AdvanceImageLoads()
{
    if (IsInitialized())
        implementation_->AdvanceImageLoads(FrameImageUploadTime);
}

std::variant<ImageHandle, std::string> D3D12Visual2DRenderer::CreatePixelImage(
    const std::uint32_t width, const std::uint32_t height, const std::span<const std::uint8_t> rgba8)
{
    return implementation_->CreatePixelImage(width, height, rgba8);
}

std::variant<ImageHandle, std::string> D3D12Visual2DRenderer::CreateCanvasImage(
    const Visual2DCanvas& canvas, const std::uint32_t width, const std::uint32_t height)
{
    return implementation_->CreateCanvasImage(canvas, width, height);
}

void D3D12Visual2DRenderer::RecordCanvasImages(const RenderContext& context)
{
    Impl& state = *implementation_;
    if (state.undrawnCanvasImages.empty())
        return;
    // Taken out first: a pass that throws is not tried again with half of its picture.
    std::vector<Impl::UndrawnCanvasImage> undrawn = std::exchange(state.undrawnCanvasImages, {});
    for (Impl::UndrawnCanvasImage& image : undrawn)
    {
        state.textureDrawing.commands.swap(image.commands);
        const Impl::RecordedPackets recorded(state.textureDrawing.commands);
        RecordCanvasTexture(image.logicalSize, state.imagePages[image.pageIndex].canvas, context, false);
    }
}

void D3D12Visual2DRenderer::ReleaseImage(const ImageHandle image) noexcept
{
    implementation_->ReleaseImage(image);
}

ReleasedImageStatistics D3D12Visual2DRenderer::ReleasedImages() const noexcept
{
    const ReleasedImageCache& kept = implementation_->releasedImages;
    return {kept.Count(), kept.Bytes(), kept.Hits()};
}

std::uint64_t D3D12Visual2DRenderer::UnknownImageDraws() const noexcept
{
    return implementation_->unknownImageDraws;
}

std::optional<Size> D3D12Visual2DRenderer::GetImageSize(
    const ImageHandle image) const noexcept
{
    return implementation_->GetImageSize(image);
}

void D3D12Visual2DRenderer::BeginScreenFrame(
    const std::uint64_t renderIndex, const std::uint32_t frameIndex)
{
    if (frameIndex >= D3D12Detail::FrameCount)
        FailContract("The Visual2D frame index is invalid.");
    // BeginFrame already waited for this slot. Release retired targets even
    // when no Canvas texture pass is submitted in the new frame.
    auto& targets = implementation_->renderTargetsInFlight[frameIndex];
    targets.targets.clear();
    targets.renderIndex = renderIndex;
    implementation_->ReleaseScreenCanvases();
    implementation_->BeginPlanes();
    implementation_->ReclaimCanvasPages();
    implementation_->screenRenderIndex = renderIndex;
    implementation_->AdvanceImageLoads(FrameImageUploadTime);
}

void D3D12Visual2DRenderer::SubmitScreen(
    const Visual2DCanvas& canvas,
    const RenderContext& context,
    const Point screenOrigin,
    const std::uint32_t canvasZOrder)
{
    Impl& state = *implementation_;
    const bool initialized = IsInitialized();
    const bool sameServices =
        context.meshRendering == state.meshRendering && context.textRendering == state.screenTextRendering;
    if (!initialized || !sameServices || context.renderIndex != state.screenRenderIndex)
    {
        FailContract("The D3D12 Visual2D renderer is not initialized for this context.");
    }
    RecordCanvasImages(context);

    if (state.screenCanvasCount == state.screenCanvases.size())
    {
        state.screenCanvases.emplace_back();
    }
    Impl::CanvasDrawing& drawing = state.screenCanvases[state.screenCanvasCount];
    canvas.CollectDrawList(drawing.commands);
    if (drawing.commands.empty())
    {
        return;
    }
    const auto scale = canvas.PixelScale();
    drawing.logicalSize = canvas.LogicalSize();
    drawing.origin = screenOrigin;
    drawing.scaleX = scale;
    drawing.scaleY = scale;
    const float textScale = ScreenTextScale(canvas);
    drawing.textScale = {textScale, textScale};
    drawing.zOrder = canvasZOrder;
    ++state.screenCanvasCount;
}

void D3D12Visual2DRenderer::DrawScreen(
    D3D12Detail::GraphicsBindings& bindings,
    const std::uint32_t frameIndex,
    const std::uint32_t width,
    const std::uint32_t height)
{
    Impl& state = *implementation_;
    // Mesh flush has retained submitted materials; fence retention owns old targets.
    state.planeDrawings.resize(state.planeDrawingCount);
    // Equal Z uses submission order. DrawList already contains tree paint order.
    const std::span<Impl::CanvasDrawing> submitted{state.screenCanvases.data(), state.screenCanvasCount};
    std::stable_sort(submitted.begin(), submitted.end(),
        [](const auto& left, const auto& right) { return left.zOrder < right.zOrder; });
    if (!submitted.empty())
    {
        state.RecordCanvases({bindings, frameIndex, width, height, state.screenRenderIndex, state.screenTarget},
            submitted);
        state.ReleaseScreenCanvases();
    }
}

void D3D12Visual2DRenderer::SubmitPlane(
    const Visual2DCanvas& canvas,
    const RenderContext& context,
    const Float4x4& surfaceWorld,
    const Size surfaceWorldSize,
    const Float4x4& viewProjection)
{
    Impl& state = *implementation_;
    const auto* frame = RenderFrameContext::Find(context);
    const bool initialized = IsInitialized();
    const bool screenContext =
        context.meshRendering == state.meshRendering && context.renderIndex == state.screenRenderIndex;
    const bool openFrame = frame != nullptr && frame->commandList != nullptr &&
        context.frameIndex < D3D12Detail::FrameCount;
    if (!initialized || !screenContext || !openFrame)
        FailContract("The world Canvas requires an active renderer frame.");
    if (!IsPositiveFinite(surfaceWorldSize))
        FailContract("A world UI plane must have positive finite size.");

    const Size canvasSize = canvas.LogicalSize();
    if (!IsPositiveFinite(canvasSize) || canvasSize.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        canvasSize.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        FailContract("The world Canvas exceeds the texture dimensions.");
    RecordCanvasImages(context);
    canvas.CollectDrawList(state.textureDrawing.commands);
    const Impl::RecordedPackets recorded(state.textureDrawing.commands);
    if (recorded.packets.empty()) return;
    const auto width = static_cast<std::uint32_t>(std::ceil(canvasSize.width));
    const auto height = static_cast<std::uint32_t>(std::ceil(canvasSize.height));

    // Each submission owns a snapshot, even if one Canvas changes twice in a frame.
    // Across frames, queue order serializes target writes and panel draws. Replaced
    // targets/materials stay alive through the existing frame fence retention.
    const auto slot = state.planeDrawingCount++;
    if (slot == state.planeDrawings.size()) state.planeDrawings.emplace_back();
    auto& drawing = state.planeDrawings[slot];
    const Float4x4 world = NativeMath::StoreFloat4x4(
        DirectX::XMMatrixScaling(surfaceWorldSize.width, surfaceWorldSize.height, 1.0F) *
        NativeMath::LoadFloat4x4(surfaceWorld));
    if (!drawing.target || drawing.target->Width() != width || drawing.target->Height() != height)
    {
        // The target this one replaces goes first: its descriptor is free for a later try once its frames are done.
        drawing = {};
        std::variant<RenderTargetTextureHandle, std::string> made =
            state.meshRendering->Textures().CreateRenderTargetTexture(width, height);
        if (const std::string* const reason = std::get_if<std::string>(&made))
        {
            // No descriptor for the target: this plane is not drawn, and the next frame tries again.
            state.ReportPlaneWithoutTarget(*reason);
            state.planeWithoutTargetMark.Submit(*state.meshRendering, state.imageMesh, world, viewProjection);
            return;
        }
        auto target = std::get<RenderTargetTextureHandle>(std::move(made));
        auto material = MeshRenderingBackend::CreatePremultipliedTextureMaterial(*state.meshRendering);
        material->SetTextureSet(target->Textures());
        drawing = {std::move(target), std::move(material)};
    }
    RecordCanvasTexture(canvasSize, drawing.target, context, true);
    MeshSubmission submission{state.imageMesh, drawing.material, world, viewProjection};
    submission.textureIndex = 0;
    state.meshRendering->Submit(std::move(submission));
}

std::variant<RenderTargetTextureHandle, std::string> D3D12Visual2DRenderer::CreateCanvasRenderTarget(
    const std::uint32_t width,
    const std::uint32_t height)
{
    if (!IsInitialized())
    {
        FailContract(
            "The D3D12 Visual2D renderer must be initialized first.");
    }
    return implementation_->meshRendering->Textures().
        CreateRenderTargetTexture(width, height);
}

void D3D12Visual2DRenderer::RenderToTexture(
    const Visual2DCanvas& canvas,
    const RenderTargetTextureHandle& target,
    const RenderContext& context)
{
    Impl& state = *implementation_;
    RecordCanvasImages(context);
    canvas.CollectDrawList(state.textureDrawing.commands);
    const Impl::RecordedPackets recorded(state.textureDrawing.commands);
    RecordCanvasTexture(canvas.LogicalSize(), target, context, false);
}

void D3D12Visual2DRenderer::RecordCanvasTexture(
    const Size canvasSize,
    const RenderTargetTextureHandle& target, const RenderContext& context,
    const bool flattenDepth)
{
    Impl& state = *implementation_;
    const auto* frame = RenderFrameContext::Find(context);
    const bool ready = IsInitialized() && target != nullptr;
    const bool openFrame = frame != nullptr && frame->bindings != nullptr &&
        context.frameIndex < D3D12Detail::FrameCount;
    if (!ready || !openFrame)
    {
        FailContract(
            "The Canvas texture pass received an invalid context.");
    }

    // A transient Scene may release its target immediately after this
    // frame is recorded. Retain it until this frame-ring slot is reused,
    // which happens only after D3D12Renderer has waited for its fence.
    Impl::FrameRenderTargetLifetime& retainedTargets =
        state.renderTargetsInFlight[context.frameIndex];
    if (retainedTargets.renderIndex != context.renderIndex)
    {
        retainedTargets.renderIndex = context.renderIndex;
        retainedTargets.targets.clear();
    }
    retainedTargets.targets.push_back(target);

    D3D12Detail::GraphicsBindings& bindings = *frame->bindings;
    ID3D12GraphicsCommandList& commandList = bindings.Commands();
    CanvasTexturePass pass(state.meshRendering->Textures(), commandList, target, *frame);
    const std::uint32_t targetWidth = target->Width();
    const std::uint32_t targetHeight = target->Height();

    Impl::CanvasDrawing& drawing = state.textureDrawing;
    drawing.logicalSize = canvasSize;
    drawing.origin = {};
    drawing.scaleX = static_cast<float>(targetWidth) / canvasSize.width;
    drawing.scaleY = static_cast<float>(targetHeight) / canvasSize.height;
    drawing.textScale = {drawing.scaleX, drawing.scaleY};
    drawing.zOrder = 0;
    state.RecordCanvases(
        {bindings, context.frameIndex, targetWidth, targetHeight, context.renderIndex, state.textureTarget, flattenDepth},
        std::span{&drawing, 1});
    pass.End();
}

bool D3D12Visual2DRenderer::IsInitialized() const noexcept
{
    return implementation_ != nullptr && implementation_->initialized;
}

} // namespace PhantomCore

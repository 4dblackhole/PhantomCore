#include "Renderer/FrameDrawRecord.h"
#include "Contract/ContractFailure.h"
#include "System/ScopeGuard.h"
#include "Renderer/GpuCrashDumps.h"
#include "Renderer/GraphicsBindings.h"
#include "Text/TextRendering.h"
#include "../../Math/DirectXMathBridge.h"
#include "Text/D3D12TextRendering.h"
#include "Texture/D3D12TextureRendering.h"
#include "Renderer/FrameResources.h"
#include "Renderer/MappedBuffer.h"
#include "Renderer/D3D12Error.h"
#include "Renderer/D3D12ResourceDescriptions.h"

#include "Shader/ShaderCompiler.h"

#include <d3dcompiler.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <optional>
#include <atomic>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <limits>
#include <list>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#pragma comment(lib, "dwrite.lib")

namespace PhantomCore
{
namespace
{
    using Microsoft::WRL::ComPtr;

    constexpr std::uint32_t AtlasWidth = 1024;
    constexpr std::uint32_t AtlasHeight = 1024;
    constexpr std::uint32_t DefaultAtlasPages = 16;
    // The most atlas pages there can be (64 MiB of glyphs): the size of the shader's page array and of the
    // descriptor block, so every batch is one draw with one table. Pages past the budget are kept only while
    // their frames are in flight; a frame that needs more than this leaves its further new glyphs blank.
    constexpr std::uint32_t MaximumAtlasPages = 64;
    static_assert(MaximumAtlasPages % DefaultAtlasPages == 0);
    // Glyph images are made up to this em size, 120 points at 96 dots per inch. Larger text enlarges that
    // image, so one huge string cannot fill the atlas; a picture is sharper for such text.
    constexpr float MaximumGlyphEmPixels = 120.0F * 96.0F / 72.0F;
    constexpr std::uint32_t GlyphPadding = 1;

    using D3D12Detail::BufferDescription;
    using D3D12Detail::ThrowIfFailed;


    // The owner object handed to DirectWrite's in-memory loader for borrowed font bytes. Without an owner the
    // loader copies the bytes; with one it reads them in place and keeps this object alive as long as it does.
    // It owns nothing: the caller of TryLoadFontMemory keeps the bytes alive (see TextRendering.h).
    class BorrowedFontBytes final : public IUnknown
    {
    public:
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID interfaceId, void** object) override
        {
            if (object == nullptr)
                return E_POINTER;
            *object = nullptr;
            if (interfaceId != __uuidof(IUnknown))
                return E_NOINTERFACE;
            *object = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }

        ULONG STDMETHODCALLTYPE AddRef() override
        {
            return ++referenceCount_;
        }

        ULONG STDMETHODCALLTYPE Release() override
        {
            const ULONG remaining = --referenceCount_;
            if (remaining == 0)
                delete this;
            return remaining;
        }

    private:
        ~BorrowedFontBytes() = default;
        std::atomic<ULONG> referenceCount_{1};
    };

    [[nodiscard]] D3D12_HEAP_PROPERTIES HeapProperties(
        const D3D12_HEAP_TYPE type) noexcept
    {
        D3D12_HEAP_PROPERTIES properties{};
        properties.Type = type;
        properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        properties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        properties.CreationNodeMask = 1;
        properties.VisibleNodeMask = 1;
        return properties;
    }


    [[nodiscard]] D3D12_RESOURCE_BARRIER TransitionBarrier(
        ID3D12Resource& resource,
        const D3D12_RESOURCE_STATES before,
        const D3D12_RESOURCE_STATES after) noexcept
    {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = &resource;
        barrier.Transition.Subresource =
            D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        return barrier;
    }

    [[nodiscard]] std::uint32_t Align(
        const std::uint32_t value,
        const std::uint32_t alignment) noexcept
    {
        return (value + alignment - 1U) & ~(alignment - 1U);
    }

    // Every font of the family has design units: glyph sizes are design-unit metrics divided by them.
    [[nodiscard]] bool HasDesignUnits(IDWriteFontFamily& family)
    {
        for (UINT32 index = 0; index < family.GetFontCount(); ++index)
        {
            ComPtr<IDWriteFont> font;
            ThrowIfFailed(family.GetFont(index, font.ReleaseAndGetAddressOf()), "IDWriteFontFamily::GetFont");
            DWRITE_FONT_METRICS metrics{};
            font->GetMetrics(&metrics);
            if (metrics.designUnitsPerEm == 0)
                return false;
        }
        return true;
    }

    [[nodiscard]] std::wstring LocalizedString(
        IDWriteLocalizedStrings& strings)
    {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (FAILED(strings.FindLocaleName(L"en-us", &index, &exists)) ||
            !exists)
        {
            index = 0;
        }

        UINT32 length = 0;
        RequireSucceeded(
            strings.GetStringLength(index, &length),
            "IDWriteLocalizedStrings::GetStringLength");
        std::wstring value(length + 1U, L'\0');
        RequireSucceeded(
            strings.GetString(index, value.data(), length + 1U),
            "IDWriteLocalizedStrings::GetString");
        value.resize(length);
        return value;
    }

    // DirectWrite's alignment for each engine alignment; anything else is the first (leading, near).
    constexpr std::array<std::pair<TextHorizontalAlignment, DWRITE_TEXT_ALIGNMENT>, 3> HorizontalAlignments{{
        {TextHorizontalAlignment::Leading, DWRITE_TEXT_ALIGNMENT_LEADING},
        {TextHorizontalAlignment::Center, DWRITE_TEXT_ALIGNMENT_CENTER},
        {TextHorizontalAlignment::Trailing, DWRITE_TEXT_ALIGNMENT_TRAILING},
    }};
    constexpr std::array<std::pair<TextVerticalAlignment, DWRITE_PARAGRAPH_ALIGNMENT>, 3> VerticalAlignments{{
        {TextVerticalAlignment::Near, DWRITE_PARAGRAPH_ALIGNMENT_NEAR},
        {TextVerticalAlignment::Center, DWRITE_PARAGRAPH_ALIGNMENT_CENTER},
        {TextVerticalAlignment::Far, DWRITE_PARAGRAPH_ALIGNMENT_FAR},
    }};
    template <typename Table, typename Alignment>
    [[nodiscard]] auto FindAlignment(const Table& table, const Alignment alignment) noexcept
    {
        const auto found = std::ranges::find(table, alignment, &Table::value_type::first);
        return found != table.end() ? found->second : table.front().second;
    }

    [[nodiscard]] DWRITE_TEXT_ALIGNMENT ToDirectWrite(const TextHorizontalAlignment alignment) noexcept
    {
        return FindAlignment(HorizontalAlignments, alignment);
    }

    [[nodiscard]] DWRITE_PARAGRAPH_ALIGNMENT ToDirectWrite(const TextVerticalAlignment alignment) noexcept
    {
        return FindAlignment(VerticalAlignments, alignment);
    }

    template <typename Value>
    void HashCombine(std::size_t& seed, const Value& value) noexcept
    {
        const std::size_t hash = std::hash<Value>{}(value);
        seed ^= hash + 0x9e3779b9U + (seed << 6U) + (seed >> 2U);
    }
}


struct Font::Impl final
{
    std::wstring familyName;
    ComPtr<IDWriteFontCollection> collection;
};

Font::Font(Key, std::unique_ptr<Impl> implementation)
    : implementation_(std::move(implementation))
{
}

Font::~Font() = default;

std::wstring_view Font::FamilyName() const noexcept
{
    return implementation_->familyName;
}

struct TextLayout::Impl final
{
    struct Glyph
    {
        std::uint16_t index{};
        Float2 origin{};
        Float4 bounds{};
    };
    struct Block
    {
        std::size_t begin{}, end{};
        Float4 bounds{};
    };
    struct Run
    {
        ComPtr<IDWriteFontFace> face;
        // The face's IUnknown, whose address keys the glyph cache. Held (not only the face) so the key and the
        // face it names are the same COM identity for the whole life of the layout.
        ComPtr<IUnknown> identity;
        float size{};
        DWRITE_MEASURING_MODE measuringMode{};
        std::vector<Glyph> glyphs;
        std::vector<Block> blocks;
    };

    void AppendRun(float originX, float originY, DWRITE_MEASURING_MODE mode, const DWRITE_GLYPH_RUN &source)
    {
        if (source.isSideways)
            FailContract("Vertical text is not supported by this text renderer.");
        DWRITE_FONT_METRICS fontMetrics{};
        source.fontFace->GetMetrics(&fontMetrics);
        // Loading refuses a font without design units (HasDesignUnits); a system fallback face that still has none
        // has no glyph sizes, so its run draws nothing.
        if (fontMetrics.designUnitsPerEm == 0)
            return;
        Run run;
        run.face = source.fontFace;
        ThrowIfFailed(source.fontFace->QueryInterface(IID_PPV_ARGS(run.identity.GetAddressOf())),
                      "IDWriteFontFace::QueryInterface");
        run.size = source.fontEmSize;
        run.measuringMode = mode;
        const float scale = source.fontEmSize / static_cast<float>(fontMetrics.designUnitsPerEm);
        std::vector<DWRITE_GLYPH_METRICS> metrics(source.glyphCount);
        ThrowIfFailed(
            source.fontFace->GetDesignGlyphMetrics(source.glyphIndices, source.glyphCount, metrics.data(), FALSE),
            "IDWriteFontFace::GetDesignGlyphMetrics");
        run.glyphs.reserve(source.glyphCount);
        const bool rtl = (source.bidiLevel & 1U) != 0;
        float pen = originX;
        for (UINT32 index = 0; index < source.glyphCount; ++index)
        {
            const float advance = source.glyphAdvances ? source.glyphAdvances[index] : 0.0F;
            if (rtl)
                pen -= advance;
            const auto offset = source.glyphOffsets ? source.glyphOffsets[index] : DWRITE_GLYPH_OFFSET{};
            Glyph glyph;
            glyph.index = source.glyphIndices[index];
            glyph.origin = {pen + (rtl ? -offset.advanceOffset : offset.advanceOffset),
                            originY - offset.ascenderOffset};
            const auto &metric = metrics[index];
            // Conservative outline bounds include grid fitting / antialias overhang.
            glyph.bounds = {
                glyph.origin.x + static_cast<float>(metric.leftSideBearing) * scale - 2.0F,
                glyph.origin.y +
                    (static_cast<float>(metric.topSideBearing) - static_cast<float>(metric.verticalOriginY)) *
                        scale -
                    2.0F,
                glyph.origin.x +
                    (static_cast<float>(metric.advanceWidth) - static_cast<float>(metric.rightSideBearing)) *
                        scale +
                    2.0F,
                glyph.origin.y +
                    (static_cast<float>(metric.advanceHeight) - static_cast<float>(metric.bottomSideBearing) -
                     static_cast<float>(metric.verticalOriginY)) *
                        scale +
                    2.0F};
            run.glyphs.push_back(glyph);
            if (!rtl)
                pen += advance;
        }
        // A long clipped title visits blocks first, then only nearby glyphs.
        for (std::size_t begin = 0; begin < run.glyphs.size(); begin += 64)
        {
            Block block{begin, std::min(begin + 64, run.glyphs.size()), run.glyphs[begin].bounds};
            for (std::size_t index = begin + 1; index < block.end; ++index)
            {
                const auto &bounds = run.glyphs[index].bounds;
                block.bounds.x = std::min(block.bounds.x, bounds.x);
                block.bounds.y = std::min(block.bounds.y, bounds.y);
                block.bounds.z = std::max(block.bounds.z, bounds.z);
                block.bounds.w = std::max(block.bounds.w, bounds.w);
            }
            run.blocks.push_back(block);
        }
        runs.push_back(std::move(run));
    }

    // Never read: the layout shares its font (see FontHandle), so a file font's collection lives as long as the
    // runs that use its faces.
    FontHandle font;
    Float2 size{};
    std::vector<TextCaretStop> caretStops;
    std::vector<Run> runs;
};

namespace
{
    // Owns the immutable text root signature and graphics pipeline.
    class TextPipeline final
    {
    public:
        void Initialize(ID3D12Device& device, const DXGI_FORMAT color,
                        const DXGI_FORMAT depth)
        {
            CreateRootSignature(device);
            CreatePipelineState(device, color, depth);
        }

        void Reset() noexcept
        {
            pipelineState_.Reset();
            rootSignature_.Reset();
        }

        void Bind(D3D12Detail::GraphicsBindings& bindings) const
        {
            bindings.RootSignature(*rootSignature_.Get());
            bindings.Pipeline(*pipelineState_.Get());
        }

    private:
        void CreateRootSignature(ID3D12Device& device)
        {
            // Root parameters expose the current atlas page, the structured
            // glyph-instance range, and the viewport size to the shaders.
            D3D12_DESCRIPTOR_RANGE atlasRange{};
            atlasRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            atlasRange.NumDescriptors = MaximumAtlasPages;
            atlasRange.BaseShaderRegister = 0;
            atlasRange.RegisterSpace = 0;
            atlasRange.OffsetInDescriptorsFromTableStart = 0;

            std::array<D3D12_ROOT_PARAMETER, 3> parameters{};
            parameters[0].ParameterType =
                D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            parameters[0].DescriptorTable.NumDescriptorRanges = 1;
            parameters[0].DescriptorTable.pDescriptorRanges =
                &atlasRange;
            parameters[0].ShaderVisibility =
                D3D12_SHADER_VISIBILITY_PIXEL;

            parameters[1].ParameterType =
                D3D12_ROOT_PARAMETER_TYPE_SRV;
            parameters[1].Descriptor.ShaderRegister = 0;
            parameters[1].Descriptor.RegisterSpace = 1;
            parameters[1].ShaderVisibility =
                D3D12_SHADER_VISIBILITY_VERTEX;

            parameters[2].ParameterType =
                D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            parameters[2].Constants.ShaderRegister = 0;
            parameters[2].Constants.RegisterSpace = 0;
            parameters[2].Constants.Num32BitValues = 2;
            parameters[2].ShaderVisibility =
                D3D12_SHADER_VISIBILITY_VERTEX;

            D3D12_STATIC_SAMPLER_DESC sampler{};
            sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.MipLODBias = 0.0F;
            sampler.MaxAnisotropy = 1;
            sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            sampler.BorderColor =
                D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
            sampler.MinLOD = 0.0F;
            sampler.MaxLOD = FLT_MAX;
            sampler.ShaderRegister = 0;
            sampler.RegisterSpace = 0;
            sampler.ShaderVisibility =
                D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_ROOT_SIGNATURE_DESC rootDescription{};
            rootDescription.NumParameters =
                static_cast<UINT>(parameters.size());
            rootDescription.pParameters = parameters.data();
            rootDescription.NumStaticSamplers = 1;
            rootDescription.pStaticSamplers = &sampler;
            rootDescription.Flags =
                D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;

            const ComPtr<ID3DBlob> serialized = D3D12Detail::SerializeRootSignature(
                rootDescription, "Text root-signature serialization failed: ",
                "No root-signature diagnostics were returned.");
            ThrowIfFailed(
                device.CreateRootSignature(
                    0,
                    serialized->GetBufferPointer(),
                    serialized->GetBufferSize(),
                    IID_PPV_ARGS(
                        rootSignature_.ReleaseAndGetAddressOf())),
                "ID3D12Device::CreateRootSignature(text)");
        }

        void CreatePipelineState(ID3D12Device& device,
            const DXGI_FORMAT renderTargetFormat, const DXGI_FORMAT depthStencilFormat)
        {
            const ComPtr<ID3DBlob> vertexShader =
                CompileShader(
                    BuiltInShader::Text,
                    "VSMain",
                    "vs_5_1");
            const ComPtr<ID3DBlob> pixelShader =
                CompileShader(
                    BuiltInShader::Text,
                    "PSMain",
                    "ps_5_1");

            D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
            pipeline.pRootSignature = rootSignature_.Get();
            pipeline.VS = {
                vertexShader->GetBufferPointer(),
                vertexShader->GetBufferSize()};
            pipeline.PS = {
                pixelShader->GetBufferPointer(),
                pixelShader->GetBufferSize()};
            pipeline.BlendState.AlphaToCoverageEnable = FALSE;
            pipeline.BlendState.IndependentBlendEnable = FALSE;
            D3D12_RENDER_TARGET_BLEND_DESC& blend =
                pipeline.BlendState.RenderTarget[0];
            blend.BlendEnable = TRUE;
            blend.LogicOpEnable = FALSE;
            blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
            blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
            blend.BlendOp = D3D12_BLEND_OP_ADD;
            blend.SrcBlendAlpha = D3D12_BLEND_ONE;
            blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
            blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            blend.LogicOp = D3D12_LOGIC_OP_NOOP;
            blend.RenderTargetWriteMask =
                D3D12_COLOR_WRITE_ENABLE_ALL;

            pipeline.SampleMask = UINT_MAX;
            pipeline.RasterizerState.FillMode =
                D3D12_FILL_MODE_SOLID;
            pipeline.RasterizerState.CullMode =
                D3D12_CULL_MODE_NONE;
            pipeline.RasterizerState.FrontCounterClockwise = FALSE;
            pipeline.RasterizerState.DepthBias =
                D3D12_DEFAULT_DEPTH_BIAS;
            pipeline.RasterizerState.DepthBiasClamp =
                D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
            pipeline.RasterizerState.SlopeScaledDepthBias =
                D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
            pipeline.RasterizerState.DepthClipEnable = TRUE;
            pipeline.RasterizerState.MultisampleEnable = FALSE;
            pipeline.RasterizerState.AntialiasedLineEnable = FALSE;
            pipeline.RasterizerState.ForcedSampleCount = 0;
            pipeline.RasterizerState.ConservativeRaster =
                D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
            pipeline.DepthStencilState.DepthEnable =
                depthStencilFormat != DXGI_FORMAT_UNKNOWN;
            pipeline.DepthStencilState.DepthWriteMask =
                D3D12_DEPTH_WRITE_MASK_ZERO;
            pipeline.DepthStencilState.DepthFunc =
                D3D12_COMPARISON_FUNC_LESS_EQUAL;
            pipeline.DepthStencilState.StencilEnable = FALSE;
            pipeline.InputLayout = {nullptr, 0};
            pipeline.PrimitiveTopologyType =
                D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            pipeline.NumRenderTargets = 1;
            pipeline.RTVFormats[0] = renderTargetFormat;
            pipeline.DSVFormat = depthStencilFormat;
            pipeline.SampleDesc.Count = 1;

            ThrowIfFailed(
                device.CreateGraphicsPipelineState(
                    &pipeline,
                    IID_PPV_ARGS(
                        pipelineState_.ReleaseAndGetAddressOf())),
                "ID3D12Device::CreateGraphicsPipelineState(text)");
        }

        ComPtr<ID3D12RootSignature> rootSignature_;
        ComPtr<ID3D12PipelineState> pipelineState_;
    };
}

namespace
{
    struct GlyphInstance final
    {
        Float4x4 transform{};
        Float2 positionPixels{};
        Float2 sizePixels{};
        Float4 uvRectangle{};
        Float4 color{1.0F, 1.0F, 1.0F, 1.0F};
        Float4 clipRectPixels{D3D12Detail::WholeTarget};
        float depth{};
        std::uint32_t pageIndex{};
    };

    struct GpuGlyphInstance final
    {
        Float4x4 transform{};
        Float2 positionPixels{};
        Float2 sizePixels{};
        Float4 uvRectangle{};
        Float4 color{1.0F, 1.0F, 1.0F, 1.0F};
        Float4 clipRectPixels{D3D12Detail::WholeTarget};
        float depth{};
        std::uint32_t atlasPage{};
    };

    static_assert(sizeof(GpuGlyphInstance) == 136);

    struct FrameInstancePage final
    {
        D3D12Detail::MappedBuffer buffer;
        std::size_t capacity{};
        std::size_t used{};
    };

    struct FrameInstanceBuffer final
    {
        std::vector<FrameInstancePage> pages;
        std::vector<FrameInstancePage> glyphUploadPages;
        // Atlas pages removed while this slot's frame was being built; released when the slot is reused.
        std::vector<ComPtr<ID3D12Resource>> retiredAtlasTextures;
        std::uint64_t renderIndex{};
    };

    struct AtlasPage final
    {
        ComPtr<ID3D12Resource> texture;
        std::uint32_t nextX{GlyphPadding};
        std::uint32_t nextY{GlyphPadding};
        std::uint32_t rowHeight{};
        std::uint8_t inFlightFrames{};
        std::uint64_t lastUsedRenderIndex{};
    };

    struct PendingGlyphUpload final
    {
        std::uint32_t pageIndex{};
        std::uint32_t destinationX{};
        std::uint32_t destinationY{};
        std::uint32_t width{};
        std::uint32_t height{};
        std::vector<std::uint8_t> pixels;
    };

    struct GlyphKey final
    {
        std::uintptr_t fontFaceIdentity{};
        std::uint32_t fontSizeBits{};
        std::uint16_t glyphIndex{};
        DWRITE_MEASURING_MODE measuringMode{};

        [[nodiscard]] bool operator==(const GlyphKey&) const noexcept =
            default;
    };

    struct GlyphKeyHash final
    {
        [[nodiscard]] std::size_t operator()(
            const GlyphKey& key) const noexcept
        {
            std::size_t result = 0;
            HashCombine(result, key.fontFaceIdentity);
            HashCombine(result, key.fontSizeBits);
            HashCombine(result, key.glyphIndex);
            HashCombine(
                result,
                static_cast<std::uint32_t>(key.measuringMode));
            return result;
        }
    };

    // Where a rasterized glyph sits in the atlas.
    struct AtlasSlot final
    {
        std::uint32_t pageIndex{};
        Float4 uvRectangle{};
    };

    struct GlyphEntry final
    {
        // Shares the face whose address is part of this entry's key, so that address cannot be reused by
        // another face while the entry exists.
        ComPtr<IUnknown> fontFaceIdentity;
        Float2 sizePixels{};
        Float2 bearingPixels{};
        // Empty for a glyph without pixels (a space): there is nothing to draw.
        std::optional<AtlasSlot> slot;
    };

    // A free place on one atlas page, and the same with the page.
    struct AtlasPoint final
    {
        std::uint32_t x{};
        std::uint32_t y{};
    };
    struct AtlasRegion final
    {
        std::uint32_t pageIndex{};
        AtlasPoint origin;
    };




    // Owns glyph rasterization, atlas descriptors and fence-protected frame arenas. The descriptors live in
    // blocks the texture heap lends, so text draws through the same heap as images and meshes.
    class GlyphAtlas final
    {
    public:
        explicit GlyphAtlas(TextRenderStatistics& counters) noexcept : statistics(counters) {}
        void Initialize(ID3D12Device& newDevice, IDWriteFactory5& factory, TextureManager& heapOwner,
                        D3D12Detail::FrameDrawRecorder* const recorder)
        {
            device = &newDevice;
            frameDraws = recorder;
            directWriteFactory = &factory;
            textures = &heapOwner;
            atlasDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            AcquireDescriptorBlock();
        }

        void BeginFrame(const std::uint32_t frameIndex, const std::uint64_t renderIndex)
        {
            currentFrameIndex = frameIndex;
            currentRenderIndex = renderIndex;
            pendingUploads.clear();
            FrameInstanceBuffer& frame = frameBuffers[frameIndex];
            if (frame.renderIndex != renderIndex)
            {
                frame.renderIndex = renderIndex;
                fullThisFrame = false;

                // The renderer waited for this slot's last frame, and every frame submitted before it.
                frame.retiredAtlasTextures.clear();
                for (auto &page : atlasPages)
                {
                    page.inFlightFrames &= static_cast<std::uint8_t>(~(1U << frameIndex));
                    // An inactive off-screen pass may skip one ring index.
                    // Engine frames older than the two-frame fence ring are complete.
                    if (renderIndex >= page.lastUsedRenderIndex && renderIndex - page.lastUsedRenderIndex >= D3D12Detail::FrameCount)
                        page.inFlightFrames = 0;
                }
                TrimAtlasPages();
                for (FrameInstancePage& page : frame.pages)
                {
                    page.used = 0;
                }
                for (auto &page : frame.glyphUploadPages)
                    page.used = 0;
            }
        }

        void MarkUsed(const std::uint32_t pageIndex)
        {
            auto& page = atlasPages[pageIndex];
            page.lastUsedRenderIndex = currentRenderIndex;
            page.inFlightFrames |= static_cast<std::uint8_t>(1U << currentFrameIndex);
        }
        [[nodiscard]] std::uint64_t RenderIndex() const noexcept { return currentRenderIndex; }
        [[nodiscard]] std::size_t PageCount() const noexcept { return atlasPages.size(); }
        void ClearPendingUploads() noexcept { pendingUploads.clear(); }
        void ClearPendingUploadsAndGlyphs() noexcept { pendingUploads.clear(); glyphCache.clear(); }
        void ReleasePages() noexcept { atlasPages.clear(); }
        // The block goes back to the texture heap. Shutdown runs after the GPU is idle.
        void ReleaseDescriptorBlock() noexcept { descriptorBlock = {}; }
        void ReleaseFrames() noexcept
        {
            // The pages unmap as they are released.
            for (FrameInstanceBuffer& frame : frameBuffers)
                frame = {};
        }
        void ResetState() noexcept
        {
            device = nullptr;
            directWriteFactory = nullptr;
            currentFrameIndex = 0;
            currentRenderIndex = 0;
            textures = nullptr;
            atlasDescriptorSize = 0;
            fullThisFrame = false;
        }
        void RecordInstances(D3D12Detail::GraphicsBindings& bindings,
            const std::uint32_t viewportWidth, const std::uint32_t viewportHeight,
            const std::span<const GlyphInstance> instances, const TextPipeline& pipeline)
        {
            UploadNewGlyphs(bindings.Commands());
            pendingUploads.clear();
            if (instances.empty())
                return;

            FrameInstanceBuffer& frame = frameBuffers[currentFrameIndex];
            std::size_t allocationStart = 0;
            const FrameInstancePage& page = UploadInstances(frame, instances, allocationStart);
            BindPipeline(bindings, pipeline, viewportWidth, viewportHeight);
            RecordBatch(bindings, page, allocationStart, instances.size());
        }
        // The glyph, or null when this frame already uses every atlas page: the glyph then stays blank and is
        // asked for again in a later frame.
        [[nodiscard]] const GlyphEntry *FindOrCreateGlyph(IDWriteFontFace &fontFace, IUnknown *identity,
                                                          const std::uint16_t glyphIndex, const float fontEmSize,
                                                          const DWRITE_MEASURING_MODE measuringMode)
        {
            const GlyphKey key{reinterpret_cast<std::uintptr_t>(identity), std::bit_cast<std::uint32_t>(fontEmSize),
                               glyphIndex, measuringMode};
            if (const auto found = glyphCache.find(key);
                found != glyphCache.end())
            {
                return &found->second;
            }
            // Asked before the glyph is rasterized, so a frame that is full costs nothing for each further glyph.
            if (fullThisFrame)
                return nullptr;

            ++statistics->glyphRasterizations;
            // Rasterize exactly one glyph. Its font-face COM identity is part
            // of the cache key, so equal glyph indices from different fonts
            // never share an atlas entry accidentally.
            const float zeroAdvance = 0.0F;
            const DWRITE_GLYPH_OFFSET zeroOffset{};
            DWRITE_GLYPH_RUN singleGlyphRun{};
            singleGlyphRun.fontFace = &fontFace;
            singleGlyphRun.fontEmSize = fontEmSize;
            singleGlyphRun.glyphCount = 1;
            singleGlyphRun.glyphIndices = &glyphIndex;
            singleGlyphRun.glyphAdvances = &zeroAdvance;
            singleGlyphRun.glyphOffsets = &zeroOffset;

            ComPtr<IDWriteGlyphRunAnalysis> analysis;
            // Grayscale directly produces the single alpha channel used by R8.
            ThrowIfFailed(directWriteFactory->CreateGlyphRunAnalysis(
                              &singleGlyphRun, nullptr, DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC, measuringMode,
                              DWRITE_GRID_FIT_MODE_ENABLED, DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, 0.0F, 0.0F,
                              analysis.ReleaseAndGetAddressOf()),
                          "IDWriteFactory3::CreateGlyphRunAnalysis");

            RECT bounds{};
            ThrowIfFailed(analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_ALIASED_1x1, &bounds),
                          "IDWriteGlyphRunAnalysis::GetAlphaTextureBounds");
            const std::uint32_t width = static_cast<std::uint32_t>(
                std::max<LONG>(bounds.right - bounds.left, 0));
            const std::uint32_t height = static_cast<std::uint32_t>(
                std::max<LONG>(bounds.bottom - bounds.top, 0));

            GlyphEntry entry;
            entry.fontFaceIdentity = identity;
            entry.sizePixels = {
                static_cast<float>(width),
                static_cast<float>(height)};
            entry.bearingPixels = {
                static_cast<float>(bounds.left),
                static_cast<float>(bounds.top)};
            // A glyph wider or taller than a page stays blank for good: nothing but a font can make one at the
            // sizes glyphs are made at.
            const bool hasPixels = width > 0 && height > 0;
            if (hasPixels && FitsAtlasPage(width, height))
            {
                entry.slot = QueueGlyphUpload(*analysis.Get(), bounds, width, height);
                fullThisFrame = !entry.slot;
                if (fullThisFrame)
                    return nullptr;
            }

            return &glyphCache.emplace(key, std::move(entry)).first->second;
        }

    private:

        FrameInstancePage& UploadInstances(FrameInstanceBuffer& frame,
            const std::span<const GlyphInstance> instances, std::size_t& allocationStart)
        {
            FrameInstancePage& page = AllocateInstanceRange(
                frame,
                instances.size(),
                allocationStart);
            auto* destination =
                reinterpret_cast<GpuGlyphInstance*>(page.buffer.Data()
                    .subspan(allocationStart * sizeof(GpuGlyphInstance), instances.size() * sizeof(GpuGlyphInstance))
                    .data());
            for (std::size_t index = 0;
                 index < instances.size();
                 ++index)
            {
                const GlyphInstance& source = instances[index];
                destination[index] = GpuGlyphInstance{
                    source.transform,
                    source.positionPixels,
                    source.sizePixels,
                    source.uvRectangle,
                    source.color,
                    source.clipRectPixels,
                    source.depth,
                    source.pageIndex};
            }
            return page;
        }

        void BindPipeline(D3D12Detail::GraphicsBindings& bindings, const TextPipeline& pipeline,
            const std::uint32_t viewportWidth, const std::uint32_t viewportHeight) const
        {
            bindings.DescriptorHeap(*TextureRenderingBackend::DescriptorHeap(*textures));
            pipeline.Bind(bindings);
            bindings.Topology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            const std::array viewportConstants{
                std::bit_cast<std::uint32_t>(
                    static_cast<float>(viewportWidth)),
                std::bit_cast<std::uint32_t>(
                    static_cast<float>(viewportHeight))};
            bindings.Commands().SetGraphicsRoot32BitConstants(
                2,
                static_cast<UINT>(viewportConstants.size()),
                viewportConstants.data(),
                0);
        }

        void RecordBatch(D3D12Detail::GraphicsBindings& bindings,
            const FrameInstancePage& page, const std::size_t firstInstance, const std::size_t instanceCount)
        {
            // One instanced draw however many atlas pages the batch uses. The bindings bind the table only when
            // it changes. On a GTX 1060 at two frames per display refresh, small text draws that each bound a
            // table again hung the GPU at the start of a later frame, ten runs out of ten; the same draws with
            // the table bound once ran for hundreds of thousands of frames.
            ID3D12GraphicsCommandList& commandList = bindings.Commands();
            bindings.Table(0, descriptorBlock.gpuStart);
            const std::size_t firstByte = firstInstance * sizeof(GpuGlyphInstance);
            commandList.SetGraphicsRootShaderResourceView(
                1, page.buffer.Resource()->GetGPUVirtualAddress() + static_cast<UINT64>(firstByte));
            D3D12Detail::MarkGpuDraw(frameDraws);
            commandList.DrawInstanced(
                6,
                static_cast<UINT>(instanceCount),
                0,
                0);
            D3D12Detail::CountDraw(frameDraws);
            ++statistics->drawCalls;
            D3D12Detail::RecordDraw(frameDraws, {
                D3D12Detail::RecordedDrawKind::Text,
                std::nullopt,
                static_cast<std::uint32_t>(instanceCount),
                sizeof(GpuGlyphInstance),
                page.buffer.Resource()->GetGPUVirtualAddress() + firstByte,
                page.capacity * sizeof(GpuGlyphInstance),
                descriptorBlock.gpuStart.ptr,
                page.buffer.Data().subspan(firstByte, instanceCount * sizeof(GpuGlyphInstance))});
        }

        // Whether an empty page can hold a glyph of this size with its padding: the copied image has
        // GlyphPadding on both sides, and TryAllocate keeps as much free around it.
        [[nodiscard]] static constexpr bool FitsAtlasPage(const std::uint32_t width, const std::uint32_t height) noexcept
        {
            constexpr std::uint32_t Around = GlyphPadding * 4U;
            return width <= AtlasWidth - Around && height <= AtlasHeight - Around;
        }

        // Where the glyph goes, after its pixels are queued for upload; empty when no page has room in this frame.
        [[nodiscard]] std::optional<AtlasSlot> QueueGlyphUpload(IDWriteGlyphRunAnalysis& analysis, const RECT& bounds,
            const std::uint32_t width, const std::uint32_t height)
        {
            const std::uint32_t uploadWidth =
                width + GlyphPadding * 2U;
            const std::uint32_t uploadHeight =
                height + GlyphPadding * 2U;
            const std::optional<AtlasRegion> region = AllocateAtlasRegion(uploadWidth, uploadHeight);
            if (!region)
                return std::nullopt;

            std::vector<std::uint8_t>& grayscalePixels = glyphPixelsScratch;
            grayscalePixels.assign(static_cast<std::size_t>(width) * height, 0U);
            ThrowIfFailed(analysis.CreateAlphaTexture(DWRITE_TEXTURE_ALIASED_1x1, &bounds, grayscalePixels.data(),
                                                       static_cast<UINT32>(grayscalePixels.size())),
                          "IDWriteGlyphRunAnalysis::CreateAlphaTexture");

            std::vector<std::uint8_t> coverage(
                static_cast<std::size_t>(uploadWidth) * uploadHeight,
                0U);
            for (std::uint32_t y = 0; y < height; ++y)
            {
                for (std::uint32_t x = 0; x < width; ++x)
                {
                    const std::uint8_t alpha = grayscalePixels[static_cast<std::size_t>(y) * width + x];
                    coverage[
                        static_cast<std::size_t>(
                            y + GlyphPadding) * uploadWidth +
                        x + GlyphPadding] = alpha;
                }
            }

            // Padding prevents filtering from sampling an adjacent glyph
            // when the UV rectangle reaches an atlas-cell edge.
            const float left = static_cast<float>(
                region->origin.x + GlyphPadding);
            const float top = static_cast<float>(
                region->origin.y + GlyphPadding);
            const AtlasSlot slot{
                region->pageIndex,
                {left / static_cast<float>(AtlasWidth),
                 top / static_cast<float>(AtlasHeight),
                 (left + static_cast<float>(width)) /
                     static_cast<float>(AtlasWidth),
                 (top + static_cast<float>(height)) /
                     static_cast<float>(AtlasHeight)}};
            pendingUploads.push_back(PendingGlyphUpload{
                region->pageIndex,
                region->origin.x,
                region->origin.y,
                uploadWidth,
                uploadHeight,
                std::move(coverage)});
            return slot;
        }

        // Room for a glyph that FitsAtlasPage: on a page that has some, on the page unused longest (emptied first)
        // once the page budget is reached, on a new page; empty when the pages reached their limit and the GPU
        // or this frame still uses every one of them.
        [[nodiscard]] std::optional<AtlasRegion> AllocateAtlasRegion(
            const std::uint32_t width,
            const std::uint32_t height)
        {
            for (std::uint32_t index = 0;
                 index < atlasPages.size();
                 ++index)
            {
                if (const std::optional<AtlasPoint> origin = TryAllocate(atlasPages[index], width, height))
                    return AtlasRegion{index, *origin};
            }

            if (atlasPages.size() >= DefaultAtlasPages)
            {
                auto candidate = atlasPages.end();
                for (auto page = atlasPages.begin(); page != atlasPages.end(); ++page)
                    if (page->inFlightFrames == 0 &&
                        (candidate == atlasPages.end() || page->lastUsedRenderIndex < candidate->lastUsedRenderIndex))
                        candidate = page;
                if (candidate != atlasPages.end())
                {
                    const auto pageIndex = static_cast<std::uint32_t>(candidate - atlasPages.begin());
                    ErasePageGlyphs(pageIndex);
                    candidate->nextX = GlyphPadding;
                    candidate->nextY = GlyphPadding;
                    candidate->rowHeight = 0;
                    return RegionOnEmptyPage(pageIndex, width, height);
                }
            }
            // Current and in-flight glyphs may temporarily exceed the soft budget, up to the limit.
            if (atlasPages.size() >= MaximumAtlasPages)
                return std::nullopt;
            CreateAtlasPage();
            return RegionOnEmptyPage(static_cast<std::uint32_t>(atlasPages.size() - 1U), width, height);
        }

        [[nodiscard]] AtlasRegion RegionOnEmptyPage(const std::uint32_t pageIndex, const std::uint32_t width,
                                                    const std::uint32_t height)
        {
            const std::optional<AtlasPoint> origin = TryAllocate(atlasPages[pageIndex], width, height);
            if (!origin)
                FailContract("A glyph that fits an atlas page must fit an empty one.");
            return {pageIndex, *origin};
        }

        // The next free place on page, or nothing when the page is full. A row that is full moves page to the
        // next row either way.
        [[nodiscard]] static std::optional<AtlasPoint> TryAllocate(
            AtlasPage& page,
            const std::uint32_t width,
            const std::uint32_t height) noexcept
        {
            if (page.nextX + width + GlyphPadding > AtlasWidth)
            {
                page.nextX = GlyphPadding;
                page.nextY += page.rowHeight + GlyphPadding;
                page.rowHeight = 0;
            }
            if (page.nextY + height + GlyphPadding > AtlasHeight)
            {
                return std::nullopt;
            }

            const AtlasPoint origin{page.nextX, page.nextY};
            page.nextX += width + GlyphPadding;
            page.rowHeight = std::max(page.rowHeight, height);
            return origin;
        }

        void CreateAtlasPage()
        {
            D3D12_RESOURCE_DESC description{};
            description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            description.Width = AtlasWidth;
            description.Height = AtlasHeight;
            description.DepthOrArraySize = 1;
            description.MipLevels = 1;
            description.Format = DXGI_FORMAT_R8_UNORM;
            description.SampleDesc.Count = 1;
            description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

            AtlasPage page;
            const D3D12_HEAP_PROPERTIES properties =
                HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
            ThrowIfFailed(
                device->CreateCommittedResource(
                    &properties,
                    D3D12_HEAP_FLAG_NONE,
                    &description,
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                    nullptr,
                    IID_PPV_ARGS(page.texture.ReleaseAndGetAddressOf())),
                "ID3D12Device::CreateCommittedResource(glyph atlas)");
            D3D12Detail::SetDebugName(*page.texture.Get(), L"Glyph atlas page");
            D3D12Detail::RecordFrameNote(frameDraws, "glyph atlas page created (pages before it, 0)", atlasPages.size());

            WriteAtlasDescriptor(page.texture.Get(), atlasPages.size());
            atlasPages.push_back(std::move(page));
        }

        void ErasePageGlyphs(std::uint32_t index)
        {
            std::erase_if(glyphCache, [index](const auto &entry)
                          { return entry.second.slot && entry.second.slot->pageIndex == index; });
            ++statistics->atlasEvictions;
        }

        void TrimAtlasPages()
        {
            while (atlasPages.size() > DefaultAtlasPages && atlasPages.back().inFlightFrames == 0)
            {
                ErasePageGlyphs(static_cast<std::uint32_t>(atlasPages.size() - 1));
                // The in-flight marks say no queued frame samples the page; the slot keeps the texture
                // through its fence anyway, so a wrong mark cannot free memory the GPU still reads.
                frameBuffers[currentFrameIndex].retiredAtlasTextures.push_back(
                    std::move(atlasPages.back().texture));
                atlasPages.pop_back();
                // The slot gets a null view again, so a draw that ever reached it would read nothing instead of
                // a texture released after its fence (at worst a missing glyph, never a page fault).
                WriteAtlasDescriptor(nullptr, atlasPages.size());
            }
        }

        // Page p is slot p of the block, which is borrowed until shutdown.
        void AcquireDescriptorBlock()
        {
            descriptorBlock = TextureRenderingBackend::AcquireDescriptorBlock(*textures);
            // A draw binds the whole block: every slot holds a null view until a page takes it.
            for (std::size_t index = 0; index < MaximumAtlasPages; ++index)
                WriteAtlasDescriptor(nullptr, index);
        }

        void WriteAtlasDescriptor(ID3D12Resource *texture, std::size_t index)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_R8_UNORM;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
            auto descriptor = descriptorBlock.cpuStart;
            descriptor.ptr += index * atlasDescriptorSize;
            device->CreateShaderResourceView(texture, &view, descriptor);
        }
        static std::size_t AlignUploadOffset(std::size_t value)
        {
            constexpr std::size_t alignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
            if (value > std::numeric_limits<std::size_t>::max() - (alignment - 1))
                FailContract("Text upload alignment overflow.");
            return (value + alignment - 1) & ~(alignment - 1);
        }

        FrameInstancePage &AllocateGlyphUpload(std::size_t bytes, std::size_t &offset)
        {
            auto &pages = frameBuffers[currentFrameIndex].glyphUploadPages;
            for (auto &page : pages)
            {
                const auto begin = AlignUploadOffset(page.used);
                if (begin <= page.capacity && bytes <= page.capacity - begin)
                {
                    offset = begin;
                    page.used = begin + bytes;
                    return page;
                }
            }
            std::size_t capacity = 65536;
            while (capacity < bytes)
            {
                if (capacity > std::numeric_limits<std::size_t>::max() / 2)
                    FailContract("Text upload capacity overflow.");
                capacity *= 2;
            }
            FrameInstancePage page;
            const auto properties = HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
            const auto description = BufferDescription(capacity);
            ComPtr<ID3D12Resource> resource;
            ThrowIfFailed(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &description,
                                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                          IID_PPV_ARGS(resource.GetAddressOf())),
                          "ID3D12Device::CreateCommittedResource(text glyph arena)");
            D3D12Detail::SetDebugName(*resource.Get(), L"Glyph upload page");
            D3D12Detail::RecordFrameNote(frameDraws, "glyph upload page created (bytes, address)", capacity,
                                         resource->GetGPUVirtualAddress());
            const D3D12_RANGE noReads{0, 0};
            page.buffer = D3D12Detail::MappedBuffer(std::move(resource), &noReads, "ID3D12Resource::Map(text glyph arena)");
            page.capacity = capacity;
            page.used = bytes;
            offset = 0;
            pages.push_back(std::move(page));
            ++statistics->uploadAllocations;
            return pages.back();
        }

        void UploadNewGlyphs(ID3D12GraphicsCommandList &commandList)
        {
            if (pendingUploads.empty())
                return;
            std::vector<bool>& touchedPages = touchedPagesScratch;
            touchedPages.assign(atlasPages.size(), false);
            std::size_t bytes = 0;
            for (const auto &upload : pendingUploads)
            {
                touchedPages[upload.pageIndex] = true;
                const auto rowPitch = Align(upload.width, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
                const auto size = static_cast<std::size_t>(rowPitch) * upload.height;
                bytes = AlignUploadOffset(bytes);
                if (size > std::numeric_limits<std::size_t>::max() - bytes)
                    FailContract("Text glyph upload size overflow.");
                bytes += size;
            }
            std::size_t bufferOffset = 0;
            auto &arena = AllocateGlyphUpload(bytes, bufferOffset);
            statistics->uploadBytes += bytes;
            D3D12Detail::MarkGpuStep(frameDraws, D3D12Detail::GpuCrashMarker::GlyphUpload);
            D3D12Detail::RecordFrameNote(frameDraws, "glyphs uploaded to the atlas (count, bytes)", pendingUploads.size(), bytes);
            std::vector<D3D12_RESOURCE_BARRIER>& barriers = barrierScratch;
            barriers.clear();
            for (std::size_t index = 0; index < atlasPages.size(); ++index)
                if (touchedPages[index])
                    barriers.push_back(TransitionBarrier(*atlasPages[index].texture.Get(),
                                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                         D3D12_RESOURCE_STATE_COPY_DEST));
            commandList.ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
            std::size_t localOffset = 0;
            for (const auto &upload : pendingUploads)
            {
                localOffset = AlignUploadOffset(localOffset);
                const auto offset = bufferOffset + localOffset;
                const auto rowPitch = Align(upload.width, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
                for (std::uint32_t row = 0; row < upload.height; ++row)
                {
                    const std::span<std::byte> line =
                        arena.buffer.Data().subspan(offset + static_cast<std::size_t>(row) * rowPitch, upload.width);
                    std::memcpy(line.data(), upload.pixels.data() + static_cast<std::size_t>(row) * upload.width,
                                line.size());
                }
                D3D12_TEXTURE_COPY_LOCATION destination{};
                destination.pResource = atlasPages[upload.pageIndex].texture.Get();
                destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                D3D12_TEXTURE_COPY_LOCATION source{};
                source.pResource = arena.buffer.Resource();
                source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                source.PlacedFootprint.Offset = offset;
                source.PlacedFootprint.Footprint = {DXGI_FORMAT_R8_UNORM, upload.width, upload.height, 1, rowPitch};
                commandList.CopyTextureRegion(&destination, upload.destinationX, upload.destinationY, 0, &source,
                                              nullptr);
                localOffset += static_cast<std::size_t>(rowPitch) * upload.height;
            }
            for (auto &barrier : barriers)
                std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
            commandList.ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        }
        [[nodiscard]] FrameInstancePage& AllocateInstanceRange(
            FrameInstanceBuffer& frame,
            const std::size_t requiredCapacity,
            std::size_t& firstInstance)
        {
            for (FrameInstancePage& page : frame.pages)
            {
                if (page.capacity - page.used >= requiredCapacity)
                {
                    firstInstance = page.used;
                    page.used += requiredCapacity;
                    return page;
                }
            }

            std::size_t capacity = 256;
            while (capacity < requiredCapacity)
            {
                capacity *= 2;
            }
            const std::size_t sizeBytes =
                capacity * sizeof(GpuGlyphInstance);
            const D3D12_HEAP_PROPERTIES properties =
                HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
            const D3D12_RESOURCE_DESC description =
                BufferDescription(sizeBytes);
            FrameInstancePage page{};
            ComPtr<ID3D12Resource> resource;
            ThrowIfFailed(
                device->CreateCommittedResource(
                    &properties,
                    D3D12_HEAP_FLAG_NONE,
                    &description,
                    D3D12_RESOURCE_STATE_GENERIC_READ,
                    nullptr,
                    IID_PPV_ARGS(
                        resource.ReleaseAndGetAddressOf())),
                "ID3D12Device::CreateCommittedResource(text instances)");
            D3D12Detail::SetDebugName(*resource.Get(), L"Text instance page");
            D3D12Detail::RecordFrameNote(frameDraws, "text instance page created (bytes, address)", sizeBytes,
                                         resource->GetGPUVirtualAddress());
            page.buffer = D3D12Detail::MappedBuffer(std::move(resource), nullptr, "ID3D12Resource::Map(text instances)");
            page.capacity = capacity;
            page.used = requiredCapacity;
            firstInstance = 0;
            frame.pages.push_back(std::move(page));
            return frame.pages.back();
        }



    private:
        // Borrowed from D3D12Renderer, which owns the device and releases its text system before it.
        ID3D12Device* device{};
        // Borrowed from the renderer, which keeps its TextureManager until this atlas is shut down.
        TextureManager* textures{};
        // Lent by the renderer, which outlives this atlas.
        D3D12Detail::FrameDrawRecorder* frameDraws{};
        // Holds the views of the pages, page 0 first.
        TextureDescriptorBlock descriptorBlock;
        std::uint32_t atlasDescriptorSize{};
        std::vector<AtlasPage> atlasPages;
        std::unordered_map<GlyphKey, GlyphEntry, GlyphKeyHash> glyphCache;
        std::vector<PendingGlyphUpload> pendingUploads;
        // Reused by every frame with new glyphs (QueueGlyphUpload, UploadNewGlyphs), so those frames allocate
        // only the padded pixels each upload keeps.
        std::vector<std::uint8_t> glyphPixelsScratch;
        std::vector<bool> touchedPagesScratch;
        std::vector<D3D12_RESOURCE_BARRIER> barrierScratch;
        std::array<FrameInstanceBuffer, D3D12Detail::FrameCount> frameBuffers{};
        std::uint32_t currentFrameIndex{};
        std::uint64_t currentRenderIndex{};
        // Set when a glyph found no room in this frame. No room can appear before the next one.
        bool fullThisFrame{};
        // Borrowed from the owning Impl's LayoutCache. Shutdown releases that factory just before ResetState
        // clears this pointer, and nothing between the two touches it.
        IDWriteFactory5* directWriteFactory{};
        // The owning Impl's, declared before this atlas.
        Borrowed<TextRenderStatistics> statistics;
    };
}

struct TextRenderSystem::Impl final
{
    using CanvasDraw = TextRenderingBackend::CanvasDraw;
    class LayoutCache final
    {
    public:
        void Initialize();
        void ClearCaches() noexcept;
        void ReleaseFactory() noexcept;
        [[nodiscard]] IDWriteFactory5* Factory() const noexcept;
        [[nodiscard]] std::variant<FontHandle, std::string> LoadSystemFont(std::wstring_view familyName);
        [[nodiscard]] std::variant<FontHandle, std::string> LoadFontFile(const std::filesystem::path& fontFile);
        [[nodiscard]] std::variant<FontHandle, std::string> LoadFontMemory(std::span<const std::byte> fontBytes);
        [[nodiscard]] TextLayoutHandle FindOrCreateLayout(std::wstring_view text,
            const TextDrawCommand& command, TextRenderStatistics& statistics);

    private:
        [[nodiscard]] std::variant<FontHandle, std::string> LoadFontFromFile(IDWriteFontFile& fontFile);

        struct LayoutKey final
        {
            // Compared by address. Sharing the font keeps that address from being reused by another font
            // while the cached layout or format still names it.
            FontHandle font;
            std::wstring text;
            std::uint32_t fontSizeBits{};
            std::uint32_t widthBits{};
            std::uint32_t heightBits{};
            TextHorizontalAlignment horizontalAlignment{};
            TextVerticalAlignment verticalAlignment{};
            std::uint16_t fontWeight{400};
            bool caretStops{};

            [[nodiscard]] bool operator==(
                const LayoutKey& other) const noexcept
            {
                const bool sameText = font.get() == other.font.get() && text == other.text;
                const bool sameBox = fontSizeBits == other.fontSizeBits && widthBits == other.widthBits &&
                                     heightBits == other.heightBits;
                const bool sameAlignment = horizontalAlignment == other.horizontalAlignment &&
                                           verticalAlignment == other.verticalAlignment;
                const bool sameOutput = fontWeight == other.fontWeight && caretStops == other.caretStops;
                return sameText && sameBox && sameAlignment && sameOutput;
            }
        };

        struct LayoutKeyView
        {
            // Borrowed for one lookup: the caller's FontHandle holds the font. Compared by identity.
            const Font &font; // style-allow(reference-member): one lookup
            std::wstring_view text;
            std::uint32_t fontSizeBits{}, widthBits{}, heightBits{};
            TextHorizontalAlignment horizontalAlignment{};
            TextVerticalAlignment verticalAlignment{};
            std::uint16_t fontWeight{400};
            bool caretStops{};
            [[nodiscard]] auto Fields() const noexcept
            {
                return std::tie(text, fontSizeBits, widthBits, heightBits, horizontalAlignment, verticalAlignment,
                                fontWeight, caretStops);
            }
            bool operator==(const LayoutKeyView &other) const noexcept
            {
                return &font == &other.font && Fields() == other.Fields();
            }
        };
        static LayoutKeyView KeyView(const LayoutKey &key) noexcept
        {
            return {*key.font,             key.text,       key.fontSizeBits,
                    key.widthBits,         key.heightBits, key.horizontalAlignment,
                    key.verticalAlignment, key.fontWeight, key.caretStops};
        }
        struct LayoutKeyHash final
        {
            using is_transparent = void;
            std::size_t operator()(const LayoutKey &key) const noexcept
            {
                return (*this)(KeyView(key));
            }
            std::size_t operator()(const LayoutKeyView &key) const noexcept
            {
                std::size_t result = 0;
                HashCombine(result, reinterpret_cast<std::uintptr_t>(&key.font));
                HashCombine(result, key.text);
                HashCombine(result, key.fontSizeBits);
                HashCombine(result, key.widthBits);
                HashCombine(result, key.heightBits);
                HashCombine(result, static_cast<std::uint32_t>(key.horizontalAlignment));
                HashCombine(result, static_cast<std::uint32_t>(key.verticalAlignment));
                HashCombine(result, key.fontWeight);
                HashCombine(result, key.caretStops);
                return result;
            }
        };
        struct LayoutKeyEqual final
        {
            using is_transparent = void;
            bool operator()(const LayoutKey &a, const LayoutKey &b) const noexcept
            {
                return a == b;
            }
            bool operator()(const LayoutKey &a, const LayoutKeyView &b) const noexcept
            {
                return KeyView(a) == b;
            }
            bool operator()(const LayoutKeyView &a, const LayoutKey &b) const noexcept
            {
                return a == KeyView(b);
            }
        };

        class GlyphRunCollector;
        static constexpr std::size_t CachedLayoutLimit = 2048;
        ComPtr<IDWriteTextFormat> FindOrCreateFormat(const TextDrawCommand& command);
        TextLayoutHandle CompileLayout(std::wstring_view text, const TextDrawCommand& command,
            const ComPtr<IDWriteTextFormat>& format);
        ComPtr<IDWriteFactory5> directWriteFactory;
        // Registered with directWriteFactory from Initialize to ReleaseFactory. It reads the borrowed bytes of
        // every memory font; each font file made from it holds a reference to it as well.
        ComPtr<IDWriteInMemoryFontFileLoader> memoryFontLoader;
        struct LayoutEntry
        {
            TextLayoutHandle layout;
            std::list<const LayoutKey *>::iterator recency;
        };
        // Map nodes own each key once; rehash preserves their addresses.
        std::list<const LayoutKey *> layoutRecency;
        std::unordered_map<LayoutKey, LayoutEntry, LayoutKeyHash, LayoutKeyEqual> layoutCache;
        struct FormatEntry
        {
            ComPtr<IDWriteTextFormat> format;
            std::list<LayoutKey>::iterator recency;
        };
        std::list<LayoutKey> formatRecency;
        std::unordered_map<LayoutKey, FormatEntry, LayoutKeyHash> formatCache;
    };

    void Initialize(
        ID3D12Device& newDevice,
        TextureManager& textures,
        D3D12Detail::FrameDrawRecorder* const frameDraws,
        const DXGI_FORMAT renderTargetFormat,
        const DXGI_FORMAT newDepthStencilFormat)
    {
        if (initialized)
        {
            FailContract(
                "TextRenderSystem is already initialized.");
        }

        layouts.Initialize();

        atlas.Initialize(newDevice, *layouts.Factory(), textures, frameDraws);
        pipeline.Initialize(newDevice, renderTargetFormat, newDepthStencilFormat);
        initialized = true;
    }

    void Shutdown() noexcept
    {
        atlas.ReleaseFrames();
        pendingInstances.clear();
        atlas.ClearPendingUploadsAndGlyphs();
        layouts.ClearCaches();
        atlas.ReleasePages();
        pipeline.Reset();
        atlas.ReleaseDescriptorBlock();
        layouts.ReleaseFactory();
        atlas.ResetState();
        statistics = {};
        initialized = false;
        frameOpen = false;
    }

    [[nodiscard]] std::variant<FontHandle, std::string> LoadSystemFont(
        const std::wstring_view familyName)
    {
        RequireInitialized();
        return layouts.LoadSystemFont(familyName);
    }

    [[nodiscard]] std::variant<FontHandle, std::string> LoadFontFile(
        const std::filesystem::path& fontFile)
    {
        RequireInitialized();
        return layouts.LoadFontFile(fontFile);
    }

    [[nodiscard]] std::variant<FontHandle, std::string> LoadFontMemory(const std::span<const std::byte> fontBytes)
    {
        RequireInitialized();
        return layouts.LoadFontMemory(fontBytes);
    }

    void BeginFrame(
        const std::uint32_t frameIndex,
        const std::uint64_t renderIndex)
    {
        RequireInitialized();
        if (frameIndex >= D3D12Detail::FrameCount)
        {
            FailContract(
                "The text frame index is outside the frame ring.");
        }
        if (frameOpen)
        {
            FailContract(
                "A text rendering frame is already open.");
        }

        if (atlas.RenderIndex() != renderIndex)
            statistics = {};
        pendingInstances.clear();
        atlas.BeginFrame(frameIndex, renderIndex);
        frameOpen = true;
    }

    static void ValidateLayoutCommand(const TextDrawCommand &command)
    {
        // The caller's style: Visual2D and the game make it from constants and their own layout, never from user data.
        if (!command.style.font)
            FailContract("TextStyle requires a valid FontHandle.");
        if (command.style.fontWeight < 1 || command.style.fontWeight > 999)
            FailContract("Text font weight must be in 1..999.");
        if (!std::isfinite(command.style.fontSizePixels) || command.style.fontSizePixels <= 0)
            FailContract("Text font size must be positive and finite.");
        const auto layout = command.layoutSizePixels;
        const bool finiteLayout = std::isfinite(layout.x) && std::isfinite(layout.y);
        if (!finiteLayout || layout.x <= 0 || layout.y <= 0)
            FailContract("Text layout size must be positive and finite.");
    }

    TextLayoutHandle CreateLayout(std::wstring_view text, const TextDrawCommand &command)
    {
        RequireInitialized();
        ValidateLayoutCommand(command);
        if (text.size() > std::numeric_limits<UINT32>::max())
            FailContract("Text exceeds DirectWrite's string length limit.");
        return layouts.FindOrCreateLayout(text, command, statistics);
    }

    void Submit(std::wstring_view text, const TextDrawCommand &command)
    {
        RequireFrameOpen();
        if (!text.empty())
            Submit(CreateLayout(text, command), command);
    }

    static bool IntersectsClip(const Float4 &localBounds, const TextDrawCommand &command)
    {
        const auto matrix = NativeMath::LoadFloat4x4(command.transform);
        float left = std::numeric_limits<float>::infinity(), top = left;
        float right = -left, bottom = -left;
        for (const auto x : {localBounds.x, localBounds.z})
            for (const auto y : {localBounds.y, localBounds.w})
            {
                const auto point = DirectX::XMVector4Transform(
                    DirectX::XMVectorSet(x + command.positionPixels.x, y + command.positionPixels.y, 0, 1), matrix);
                const float px = DirectX::XMVectorGetX(point), py = DirectX::XMVectorGetY(point);
                left = std::min(left, px);
                right = std::max(right, px);
                top = std::min(top, py);
                bottom = std::max(bottom, py);
            }
        const Float4 clip = command.clipRectPixels.value_or(D3D12Detail::WholeTarget);
        return left < clip.z && top < clip.w && right > clip.x && bottom > clip.y;
    }

    void Submit(const TextLayoutHandle &layout, const TextDrawCommand &command)
    {
        RequireFrameOpen();
        if (!layout)
            FailContract("A prepared text layout is required.");
        for (const auto &run : layout->implementation_->runs)
        {
            const float imageEm = std::min(run.size, MaximumGlyphEmPixels);
            const float enlarged = run.size / imageEm;
            for (const auto &block : run.blocks)
            {
                if (!IntersectsClip(block.bounds, command))
                    continue;
                for (std::size_t index = block.begin; index < block.end; ++index)
                {
                    const auto &prepared = run.glyphs[index];
                    if (!IntersectsClip(prepared.bounds, command))
                        continue;
                    const GlyphEntry *const glyph = atlas.FindOrCreateGlyph(
                        *run.face.Get(), run.identity.Get(), prepared.index, imageEm, run.measuringMode);
                    if (glyph == nullptr)
                    {
                        ++statistics.skippedGlyphs;
                        continue;
                    }
                    if (!glyph->slot)
                        continue;
                    atlas.MarkUsed(glyph->slot->pageIndex);
                    pendingInstances.push_back(
                        GlyphInstance{command.transform,
                                      {command.positionPixels.x + prepared.origin.x + glyph->bearingPixels.x * enlarged,
                                       command.positionPixels.y + prepared.origin.y + glyph->bearingPixels.y * enlarged},
                                      {glyph->sizePixels.x * enlarged, glyph->sizePixels.y * enlarged},
                                      glyph->slot->uvRectangle,
                                      command.style.color,
                                      command.clipRectPixels.value_or(D3D12Detail::WholeTarget),
                                      command.depth,
                                      glyph->slot->pageIndex});
                    ++statistics.submittedGlyphs;
                }
            }
        }
    }
    void Flush(
        D3D12Detail::GraphicsBindings& bindings,
        const std::uint32_t viewportWidth,
        const std::uint32_t viewportHeight)
    {
        RequireFrameOpen();
        if (viewportWidth != 0 && viewportHeight != 0)
        {
            atlas.RecordInstances(bindings, viewportWidth, viewportHeight, pendingInstances, pipeline);
        }
        pendingInstances.clear();
        atlas.ClearPendingUploads();
        frameOpen = false;
    }

    void DrawCanvasBatch(
        D3D12Detail::GraphicsBindings& bindings,
        const std::uint32_t viewportWidth,
        const std::uint32_t viewportHeight,
        const std::span<const CanvasDraw> draws)
    {
        RequireFrameOpen();
        // Direct text stays queued for the final pass. Atlas uploads are
        // shared so either pass can use a glyph prepared by the other.
        const auto first = pendingInstances.size();
        for (const auto& draw : draws)
        {
            Submit(draw.layout, draw.command);
        }
        atlas.RecordInstances(bindings, viewportWidth, viewportHeight,
            std::span<const GlyphInstance>(pendingInstances).subspan(first), pipeline);
        pendingInstances.resize(first);
    }










    void RequireInitialized() const
    {
        if (!initialized)
        {
            FailContract(
                "TextRenderSystem is not initialized.");
        }
    }

    void RequireFrameOpen() const
    {
        RequireInitialized();
        if (!frameOpen)
        {
            FailContract(
                "Text submission requires an open frame.");
        }
    }

    LayoutCache layouts;
    TextPipeline pipeline;
    std::vector<GlyphInstance> pendingInstances;
    TextRenderStatistics statistics{};
    GlyphAtlas atlas{statistics};
    bool initialized{};
    bool frameOpen{};
};

class TextRenderSystem::Impl::LayoutCache::GlyphRunCollector final : public IDWriteTextRenderer
{
public:
  // owner is the layout CompileLayout is filling; DirectWrite calls this renderer only inside that Draw.
  explicit GlyphRunCollector(TextLayout::Impl &owner) noexcept : owner_(owner)
  {
  }
    HRESULT STDMETHODCALLTYPE QueryInterface(
        REFIID interfaceId,
        void** object) override
    {
        if (object == nullptr)
        {
            return E_POINTER;
        }
        *object = nullptr;
        if (interfaceId == __uuidof(IUnknown) ||
            interfaceId == __uuidof(IDWritePixelSnapping) ||
            interfaceId == __uuidof(IDWriteTextRenderer))
        {
            *object = static_cast<IDWriteTextRenderer*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++referenceCount_;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = --referenceCount_;
        if (remaining == 0)
        {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(
        void*,
        BOOL* disabled) override
    {
        if (disabled == nullptr)
        {
            return E_POINTER;
        }
        *disabled = FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentTransform(
        void*,
        DWRITE_MATRIX* transform) override
    {
        if (transform == nullptr)
        {
            return E_POINTER;
        }
        *transform = DWRITE_MATRIX{
            1.0F,
            0.0F,
            0.0F,
            1.0F,
            0.0F,
            0.0F};
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(
        void*,
        FLOAT* pixelsPerDip) override
    {
        if (pixelsPerDip == nullptr)
        {
            return E_POINTER;
        }
        *pixelsPerDip = 1.0F;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawGlyphRun(
        void*,
        const FLOAT baselineOriginX,
        const FLOAT baselineOriginY,
        const DWRITE_MEASURING_MODE measuringMode,
        const DWRITE_GLYPH_RUN* glyphRun,
        const DWRITE_GLYPH_RUN_DESCRIPTION*,
        IUnknown*) override
    {
        if (glyphRun == nullptr)
        {
            return E_INVALIDARG;
        }

        try
        {
            owner_.AppendRun(baselineOriginX, baselineOriginY, measuringMode, *glyphRun);
            return S_OK;
        }
        // style-allow(catch): a COM callback must not throw into DirectWrite; the layout rethrows it after Draw.
        catch (...)
        {
            error_ = std::current_exception();
            return E_FAIL;
        }
    }

    HRESULT STDMETHODCALLTYPE DrawUnderline(
        void*,
        FLOAT,
        FLOAT,
        const DWRITE_UNDERLINE*,
        IUnknown*) override
    {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawStrikethrough(
        void*,
        FLOAT,
        FLOAT,
        const DWRITE_STRIKETHROUGH*,
        IUnknown*) override
    {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawInlineObject(
        void*,
        FLOAT,
        FLOAT,
        IDWriteInlineObject*,
        BOOL,
        BOOL,
        IUnknown*) override
    {
        return E_NOTIMPL;
    }

    [[nodiscard]] const std::exception_ptr& Error() const noexcept
    {
        return error_;
    }

private:
    std::atomic<ULONG> referenceCount_{1};
    // Borrowed for one Draw: CompileLayout owns the layout until after Draw returns and releases this collector.
    TextLayout::Impl &owner_; // style-allow(reference-member): one Draw call
    std::exception_ptr error_;
};

void TextRenderSystem::Impl::LayoutCache::Initialize()
{
    ThrowIfFailed(
        DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory5),
            reinterpret_cast<IUnknown**>(
                directWriteFactory.ReleaseAndGetAddressOf())),
        "DWriteCreateFactory");
    ThrowIfFailed(
        directWriteFactory->CreateInMemoryFontFileLoader(memoryFontLoader.ReleaseAndGetAddressOf()),
        "IDWriteFactory5::CreateInMemoryFontFileLoader");
    RequireSucceeded(
        directWriteFactory->RegisterFontFileLoader(memoryFontLoader.Get()),
        "IDWriteFactory::RegisterFontFileLoader");
}

void TextRenderSystem::Impl::LayoutCache::ClearCaches() noexcept
{
    layoutCache.clear();
    layoutRecency.clear();
    formatCache.clear();
    formatRecency.clear();
}

void TextRenderSystem::Impl::LayoutCache::ReleaseFactory() noexcept
{
    // The shared factory would keep a registered loader for the rest of the process. A font that outlives this
    // keeps its own reference to the loader object.
    if (directWriteFactory != nullptr && memoryFontLoader != nullptr)
        static_cast<void>(directWriteFactory->UnregisterFontFileLoader(memoryFontLoader.Get()));
    memoryFontLoader.Reset();
    directWriteFactory.Reset();
}

IDWriteFactory5* TextRenderSystem::Impl::LayoutCache::Factory() const noexcept
{
    return directWriteFactory.Get();
}

// A family that is not installed is a result; a failing DirectWrite throws.
[[nodiscard]] std::variant<FontHandle, std::string> TextRenderSystem::Impl::LayoutCache::LoadSystemFont(
    const std::wstring_view familyName)
{
    if (familyName.empty())
    {
        return std::string("A system font family name cannot be empty.");
    }

    const std::wstring family(familyName);
    ComPtr<IDWriteFontCollection> collection;
    ThrowIfFailed(
        directWriteFactory->GetSystemFontCollection(
            collection.ReleaseAndGetAddressOf()),
        "IDWriteFactory::GetSystemFontCollection");
    UINT32 familyIndex = 0;
    BOOL exists = FALSE;
    ThrowIfFailed(
        collection->FindFamilyName(
            family.c_str(),
            &familyIndex,
            &exists),
        "IDWriteFontCollection::FindFamilyName");
    if (!exists)
    {
        return std::string("The requested system font family is unavailable.");
    }

    auto fontImplementation = std::make_unique<Font::Impl>();
    fontImplementation->familyName = family;
    return std::make_shared<Font>(Font::Key{}, std::move(fontImplementation));
}

// A file that is missing or is not a font is a result, with the text ThrowIfFailed would report; a failing
// DirectWrite throws.
[[nodiscard]] std::variant<FontHandle, std::string> TextRenderSystem::Impl::LayoutCache::LoadFontFile(
    const std::filesystem::path& fontFile)
{
    const std::filesystem::path absolutePath =
        std::filesystem::absolute(fontFile);
    if (!std::filesystem::is_regular_file(absolutePath))
    {
        return "Font file was not found: " +
            absolutePath.string();
    }

    ComPtr<IDWriteFontFile> directWriteFontFile;
    if (const HRESULT referenced = directWriteFactory->CreateFontFileReference(
            absolutePath.c_str(),
            nullptr,
            directWriteFontFile.ReleaseAndGetAddressOf());
        FAILED(referenced))
    {
        return D3D12Detail::FailureMessage(referenced, "IDWriteFactory::CreateFontFileReference");
    }
    return LoadFontFromFile(*directWriteFontFile.Get());
}

// Bytes that are empty or are not a font are a result; a failing DirectWrite throws. DirectWrite reads the bytes
// in place for as long as the font lives.
[[nodiscard]] std::variant<FontHandle, std::string> TextRenderSystem::Impl::LayoutCache::LoadFontMemory(
    const std::span<const std::byte> fontBytes)
{
    if (fontBytes.empty())
        return std::string("The font bytes are empty.");
    if (fontBytes.size() > std::numeric_limits<UINT32>::max())
        return std::string("The font bytes are too large for DirectWrite.");

    ComPtr<IUnknown> borrowed;
    // style-allow(raw-new): a COM object owns itself through its reference count; the ComPtr takes the first one.
    borrowed.Attach(new BorrowedFontBytes());
    ComPtr<IDWriteFontFile> directWriteFontFile;
    if (const HRESULT referenced = memoryFontLoader->CreateInMemoryFontFileReference(
            directWriteFactory.Get(),
            fontBytes.data(),
            static_cast<UINT32>(fontBytes.size()),
            borrowed.Get(),
            directWriteFontFile.ReleaseAndGetAddressOf());
        FAILED(referenced))
    {
        return D3D12Detail::FailureMessage(
            referenced, "IDWriteInMemoryFontFileLoader::CreateInMemoryFontFileReference");
    }
    return LoadFontFromFile(*directWriteFontFile.Get());
}

// The font set, collection and family of one font file, shared by file and memory fonts. A file that is not a
// font is a result; a failing DirectWrite throws.
[[nodiscard]] std::variant<FontHandle, std::string> TextRenderSystem::Impl::LayoutCache::LoadFontFromFile(
    IDWriteFontFile& fontFile)
{
    ComPtr<IDWriteFontSetBuilder1> fontSetBuilder;
    ThrowIfFailed(
        directWriteFactory->CreateFontSetBuilder(
            fontSetBuilder.ReleaseAndGetAddressOf()),
        "IDWriteFactory5::CreateFontSetBuilder");
    if (const HRESULT added = fontSetBuilder->AddFontFile(&fontFile); FAILED(added))
        return D3D12Detail::FailureMessage(added, "IDWriteFontSetBuilder1::AddFontFile");

    ComPtr<IDWriteFontSet> fontSet;
    if (const HRESULT built = fontSetBuilder->CreateFontSet(fontSet.ReleaseAndGetAddressOf()); FAILED(built))
        return D3D12Detail::FailureMessage(built, "IDWriteFontSetBuilder::CreateFontSet");

    ComPtr<IDWriteFontCollection1> fontCollection;
    if (const HRESULT collected = directWriteFactory->CreateFontCollectionFromFontSet(
            fontSet.Get(),
            fontCollection.ReleaseAndGetAddressOf());
        FAILED(collected))
    {
        return D3D12Detail::FailureMessage(collected, "IDWriteFactory3::CreateFontCollectionFromFontSet");
    }
    if (fontCollection->GetFontFamilyCount() == 0)
    {
        return std::string("The font file contains no font families.");
    }

    ComPtr<IDWriteFontFamily> family;
    ThrowIfFailed(
        fontCollection->GetFontFamily(
            0,
            family.ReleaseAndGetAddressOf()),
        "IDWriteFontCollection::GetFontFamily");
    if (!HasDesignUnits(*family.Get()))
        return std::string("A font must have nonzero design units per em.");
    ComPtr<IDWriteLocalizedStrings> familyNames;
    ThrowIfFailed(
        family->GetFamilyNames(
            familyNames.ReleaseAndGetAddressOf()),
        "IDWriteFontFamily::GetFamilyNames");

    auto fontImplementation = std::make_unique<Font::Impl>();
    fontImplementation->familyName =
        LocalizedString(*familyNames.Get());
    ThrowIfFailed(
        fontCollection.As(&fontImplementation->collection),
        "IDWriteFontCollection1::QueryInterface");
    return std::make_shared<Font>(Font::Key{}, std::move(fontImplementation));
}

ComPtr<IDWriteTextFormat> TextRenderSystem::Impl::LayoutCache::FindOrCreateFormat(const TextDrawCommand &command)
{
    const Font::Impl &font = *command.style.font->implementation_;
    LayoutKey formatKey{command.style.font,
                        {},
                        std::bit_cast<std::uint32_t>(command.style.fontSizePixels),
                        0,
                        0,
                        command.horizontalAlignment,
                        command.verticalAlignment,
                        command.style.fontWeight};
    ComPtr<IDWriteTextFormat> format;
    const auto cachedFormat = formatCache.find(formatKey);
    if (cachedFormat != formatCache.end())
    {
        format = cachedFormat->second.format;
        formatRecency.splice(formatRecency.begin(), formatRecency, cachedFormat->second.recency);
        return format;
    }

    ThrowIfFailed(directWriteFactory->CreateTextFormat(
                      font.familyName.c_str(), font.collection.Get(),
                      static_cast<DWRITE_FONT_WEIGHT>(command.style.fontWeight), DWRITE_FONT_STYLE_NORMAL,
                      DWRITE_FONT_STRETCH_NORMAL, command.style.fontSizePixels, L"ko-kr",
                      format.ReleaseAndGetAddressOf()),
                  "IDWriteFactory::CreateTextFormat");
    RequireSucceeded(format->SetTextAlignment(ToDirectWrite(command.horizontalAlignment)),
                     "IDWriteTextFormat::SetTextAlignment");
    RequireSucceeded(format->SetParagraphAlignment(ToDirectWrite(command.verticalAlignment)),
                     "IDWriteTextFormat::SetParagraphAlignment");
    RequireSucceeded(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), "IDWriteTextFormat::SetWordWrapping");

    if (formatCache.size() >= CachedLayoutLimit)
    {
        formatCache.erase(formatRecency.back());
        formatRecency.pop_back();
    }
    formatRecency.push_front(formatKey);
    // Undoes the recency entry when the cache cannot grow; the failure continues.
    ScopeGuard undoRecency{[this]() noexcept { formatRecency.pop_front(); }};
    formatCache.emplace(std::move(formatKey), FormatEntry{format, formatRecency.begin()});
    undoRecency.Dismiss();

    return format;
}

// The caret stops of a single left-to-right line, from the same layout that is drawn: the line's start (which
// carries the alignment offset) plus the running width of each cluster.
[[nodiscard]] static std::vector<TextCaretStop> MeasureCaretStops(IDWriteTextLayout& layout)
{
    UINT32 clusterCount = 0;
    const HRESULT counted = layout.GetClusterMetrics(nullptr, 0, &clusterCount);
    if (counted != E_NOT_SUFFICIENT_BUFFER)
        ThrowIfFailed(counted, "IDWriteTextLayout::GetClusterMetrics");
    std::vector<DWRITE_CLUSTER_METRICS> clusters(clusterCount);
    if (clusterCount != 0)
        ThrowIfFailed(layout.GetClusterMetrics(clusters.data(), clusterCount, &clusterCount),
                      "IDWriteTextLayout::GetClusterMetrics");
    FLOAT startX = 0.0F;
    FLOAT startY = 0.0F;
    DWRITE_HIT_TEST_METRICS start{};
    ThrowIfFailed(layout.HitTestTextPosition(0, FALSE, &startX, &startY, &start),
                  "IDWriteTextLayout::HitTestTextPosition");
    std::vector<TextCaretStop> stops;
    stops.reserve(clusters.size() + 1);
    stops.push_back({0, startX});
    std::uint32_t index = 0;
    float x = startX;
    for (const DWRITE_CLUSTER_METRICS& cluster : clusters)
    {
        index += cluster.length;
        x += cluster.width;
        stops.push_back({index, x});
    }
    return stops;
}

TextLayoutHandle TextRenderSystem::Impl::LayoutCache::CompileLayout(std::wstring_view text, const TextDrawCommand &command,
                               const ComPtr<IDWriteTextFormat> &format)
{
    ComPtr<IDWriteTextLayout> layout;
    ThrowIfFailed(directWriteFactory->CreateTextLayout(
                      text.empty() ? L"" : text.data(), static_cast<UINT32>(text.size()), format.Get(),
                      command.layoutSizePixels.x, command.layoutSizePixels.y, layout.ReleaseAndGetAddressOf()),
                  "IDWriteFactory::CreateTextLayout");
    auto prepared = std::make_unique<TextLayout::Impl>();
    prepared->font = command.style.font;
    ComPtr<GlyphRunCollector> collector;
    // style-allow(raw-new): a COM object, as BorrowedFontBytes.
    collector.Attach(new GlyphRunCollector(*prepared));
    const HRESULT result = layout->Draw(nullptr, collector.Get(), 0, 0);
    if (collector->Error())
        std::rethrow_exception(collector->Error());
    ThrowIfFailed(result, "IDWriteTextLayout::Draw");
    DWRITE_TEXT_METRICS metrics{};
    ThrowIfFailed(layout->GetMetrics(&metrics), "IDWriteTextLayout::GetMetrics");
    prepared->size = {metrics.widthIncludingTrailingWhitespace, metrics.height};
    if (command.measureCaretStops)
        prepared->caretStops = MeasureCaretStops(*layout.Get());
    return std::make_shared<TextLayout>(TextLayout::Key{}, std::move(prepared));
}

[[nodiscard]] TextLayoutHandle TextRenderSystem::Impl::LayoutCache::FindOrCreateLayout(const std::wstring_view text, const TextDrawCommand &command, TextRenderStatistics& statistics)
{
    const LayoutKeyView lookup{*command.style.font,
                               text,
                               std::bit_cast<std::uint32_t>(command.style.fontSizePixels),
                               std::bit_cast<std::uint32_t>(command.layoutSizePixels.x),
                               std::bit_cast<std::uint32_t>(command.layoutSizePixels.y),
                               command.horizontalAlignment,
                               command.verticalAlignment,
                               command.style.fontWeight,
                               command.measureCaretStops};
    if (const auto found = layoutCache.find(lookup); found != layoutCache.end())
    {
        layoutRecency.splice(layoutRecency.begin(), layoutRecency, found->second.recency);
        return found->second.layout;
    }
    LayoutKey key{command.style.font, std::wstring(text),         lookup.fontSizeBits,      lookup.widthBits,
                  lookup.heightBits,  lookup.horizontalAlignment, lookup.verticalAlignment, lookup.fontWeight,
                  lookup.caretStops};
    // Keep the working set across frames. Evict one least-recently
    // used layout; clearing everything made 129 static labels thrash.
    if (layoutCache.size() >= CachedLayoutLimit)
    {
        layoutCache.erase(*layoutRecency.back());
        layoutRecency.pop_back();
    }

    auto handle = CompileLayout(text, command, FindOrCreateFormat(command));
    ++statistics.layoutCreations;
    const auto inserted = layoutCache.emplace(std::move(key), LayoutEntry{handle, {}}).first;
    // Undoes the cache entry when its recency cannot grow; the failure continues.
    ScopeGuard undoEntry{[this, inserted]() noexcept { layoutCache.erase(inserted); }};
    layoutRecency.push_front(&inserted->first);
    inserted->second.recency = layoutRecency.begin();
    undoEntry.Dismiss();
    return handle;
}

TextRenderSystem::TextRenderSystem()
    : implementation_(std::make_unique<Impl>())
{
}

TextRenderSystem::~TextRenderSystem()
{
    implementation_->Shutdown();
}

void TextRenderingBackend::Initialize(
    TextRenderSystem& text,
    ID3D12Device& device,
    TextureManager& textures,
    D3D12Detail::FrameDrawRecorder* const frameDraws,
    const DXGI_FORMAT renderTargetFormat,
    const DXGI_FORMAT depthStencilFormat)
{
    text.implementation_->Initialize(
        device,
        textures,
        frameDraws,
        renderTargetFormat,
        depthStencilFormat);
}

void TextRenderingBackend::Shutdown(TextRenderSystem& text) noexcept
{
    text.implementation_->Shutdown();
}

std::variant<FontHandle, std::string> TextRenderSystem::TryLoadSystemFont(
    const std::wstring_view familyName)
{
    return implementation_->LoadSystemFont(familyName);
}

std::variant<FontHandle, std::string> TextRenderSystem::TryLoadFontFile(
    const std::filesystem::path& fontFile)
{
    return implementation_->LoadFontFile(fontFile);
}

std::variant<FontHandle, std::string> TextRenderSystem::TryLoadFontMemory(
    const std::span<const std::byte> fontBytes)
{
    return implementation_->LoadFontMemory(fontBytes);
}

TextLayout::TextLayout(Key, std::unique_ptr<Impl> implementation) : implementation_(std::move(implementation))
{
}
TextLayout::~TextLayout() = default;
Float2 TextLayout::SizePixels() const noexcept
{
    return implementation_->size;
}
std::span<const TextCaretStop> TextLayout::CaretStopsPixels() const noexcept
{
    return implementation_->caretStops;
}

TextLayoutHandle TextRenderSystem::CreateLayout(std::wstring_view text, const TextDrawCommand &command)
{
    return implementation_->CreateLayout(text, command);
}

void TextRenderSystem::Submit(const TextLayoutHandle &layout, const TextDrawCommand &command)
{
    implementation_->Submit(layout, command);
}

TextRenderStatistics TextRenderSystem::Statistics() const noexcept
{
    auto result = implementation_->statistics;
    result.atlasPages = implementation_->atlas.PageCount();
    return result;
}

void TextRenderingBackend::BeginFrame(
    TextRenderSystem& text,
    const std::uint32_t frameIndex,
    const std::uint64_t renderIndex)
{
    text.implementation_->BeginFrame(frameIndex, renderIndex);
}

void TextRenderSystem::Submit(
    const std::wstring_view text,
    const TextDrawCommand& command)
{
    implementation_->Submit(text, command);
}

void TextRenderingBackend::Flush(
    TextRenderSystem& text,
    D3D12Detail::GraphicsBindings& bindings,
    const std::uint32_t viewportWidth,
    const std::uint32_t viewportHeight)
{
    text.implementation_->Flush(
        bindings,
        viewportWidth,
        viewportHeight);
}

void TextRenderingBackend::DrawCanvasBatch(
    TextRenderSystem& text,
    D3D12Detail::GraphicsBindings& bindings,
    const std::uint32_t viewportWidth,
    const std::uint32_t viewportHeight,
    const std::span<const CanvasDraw> draws)
{
    text.implementation_->DrawCanvasBatch(bindings, viewportWidth, viewportHeight, draws);
}

} // namespace PhantomCore

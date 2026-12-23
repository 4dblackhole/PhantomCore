#include "Visual2D/DevelopmentDisplay.h"

#if defined(PHANTOMCORE_DEVELOPMENT_DISPLAY)

#include "Mesh/D3D12MeshRendering.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <variant>
#include <vector>

namespace PhantomCore::D3D12Detail
{
namespace
{
    // The mark's texture: diagonal stripes with a band across the middle that carries the words.
    constexpr std::uint32_t MarkSide = 64;
    constexpr std::uint32_t StripeWidth = 8;
    constexpr std::uint32_t BandTop = 24;
    constexpr std::uint32_t BandBottom = 40;
    using Rgba = std::array<std::uint8_t, 4>;
    constexpr Rgba Magenta{255, 0, 255, 255};
    constexpr Rgba Black{0, 0, 0, 255};
    constexpr Rgba White{255, 255, 255, 255};

    // The letters of the words, five columns by seven rows, a row per byte with the left column in bit 4.
    constexpr std::uint32_t GlyphWidth = 5;
    constexpr std::uint32_t GlyphHeight = 7;
    constexpr std::uint32_t GlyphAdvance = GlyphWidth + 1;
    using Glyph = std::array<std::uint8_t, GlyphHeight>;
    constexpr Glyph LetterN{0b10001, 0b11001, 0b10101, 0b10101, 0b10011, 0b10001, 0b10001};
    constexpr Glyph LetterO{0b01110, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110};
    constexpr Glyph LetterS{0b01111, 0b10000, 0b10000, 0b01110, 0b00001, 0b00001, 0b11110};
    constexpr Glyph LetterL{0b10000, 0b10000, 0b10000, 0b10000, 0b10000, 0b10000, 0b11111};
    constexpr Glyph LetterT{0b11111, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100};
    constexpr Glyph Space{};
    constexpr std::array Words{LetterN, LetterO, Space, LetterS, LetterL, LetterO, LetterT};
    constexpr std::uint32_t WordsWidth = static_cast<std::uint32_t>(Words.size()) * GlyphAdvance - 1;
    constexpr std::uint32_t WordsLeft = (MarkSide - WordsWidth) / 2;
    constexpr std::uint32_t WordsTop = BandTop + (BandBottom - BandTop - GlyphHeight) / 2;

    // Whether the words cover the texel.
    [[nodiscard]] constexpr bool InWords(const std::uint32_t x, const std::uint32_t y) noexcept
    {
        const bool inRows = y >= WordsTop && y < WordsTop + GlyphHeight;
        if (!inRows || x < WordsLeft || x >= WordsLeft + WordsWidth)
            return false;
        const std::uint32_t column = (x - WordsLeft) % GlyphAdvance;
        if (column >= GlyphWidth)
            return false;
        const Glyph& glyph = Words[(x - WordsLeft) / GlyphAdvance];
        return ((glyph[y - WordsTop] >> (GlyphWidth - 1 - column)) & 1U) != 0;
    }

    [[nodiscard]] constexpr Rgba MarkTexel(const std::uint32_t x, const std::uint32_t y) noexcept
    {
        if (InWords(x, y))
            return White;
        if (y >= BandTop && y < BandBottom)
            return Black;
        return ((x + y) / StripeWidth) % 2 == 0 ? Magenta : Black;
    }

    // Tightly packed RGBA8 rows, top row first.
    [[nodiscard]] std::vector<std::uint8_t> MarkPixels()
    {
        std::vector<std::uint8_t> pixels;
        pixels.reserve(static_cast<std::size_t>(MarkSide) * MarkSide * 4);
        for (std::uint32_t y = 0; y < MarkSide; ++y)
            for (std::uint32_t x = 0; x < MarkSide; ++x)
            {
                const Rgba texel = MarkTexel(x, y);
                pixels.insert(pixels.end(), texel.begin(), texel.end());
            }
        return pixels;
    }
} // namespace

void PlaneWithoutTargetMark::Create(MeshRenderSystem& meshes)
{
    const std::vector<std::uint8_t> pixels = MarkPixels();
    std::variant<TextureSetHandle, std::string> made = meshes.Textures().TryCreateTextureSet(MarkSide, MarkSide, pixels);
    // The renderer makes the mark first, so a block is free; without one the planes show nothing, as in Release.
    if (!std::holds_alternative<TextureSetHandle>(made))
        return;
    material_ = MeshRenderingBackend::CreatePremultipliedTextureMaterial(meshes);
    material_->SetTextureSet(std::get<TextureSetHandle>(std::move(made)));
}

void PlaneWithoutTargetMark::Release() noexcept
{
    material_.reset();
}

void PlaneWithoutTargetMark::Submit(MeshRenderSystem& meshes, const GpuMeshHandle& mesh, const Float4x4& world,
                                    const Float4x4& viewProjection) const
{
    if (!material_)
        return;
    MeshSubmission submission{mesh, material_, world, viewProjection};
    submission.textureIndex = 0;
    meshes.Submit(std::move(submission));
}
} // namespace PhantomCore::D3D12Detail

#endif // PHANTOMCORE_DEVELOPMENT_DISPLAY

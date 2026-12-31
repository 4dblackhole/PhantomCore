#pragma once

// DirectWrite-backed text layout with a native D3D12 glyph-atlas renderer.
// Public types intentionally hide DirectWrite objects and atlas resources.

#include "../../Math/Math.h"
#include "System/Borrowed.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>


namespace PhantomCore
{
enum class TextHorizontalAlignment : std::uint8_t
{
    Leading,
    Center,
    Trailing,
};

enum class TextVerticalAlignment : std::uint8_t
{
    Near,
    Center,
    Far,
};

class Font final
{
public:
    ~Font();

    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;

    [[nodiscard]] std::wstring_view FamilyName() const noexcept;

    // Only TextRenderSystem makes fonts. The constructor is public for std::make_shared; the key keeps it the
    // engine's.
    class Key final
    {
        friend class TextRenderSystem;
        Key() = default;
    };
    struct Impl;
    // One owner: the Font; sharing is FontHandle's job.
    Font(Key, std::unique_ptr<Impl> implementation);

private:
    friend class TextRenderSystem;
    std::unique_ptr<Impl> implementation_;
};

// Shared by the Client's TextStyles, the layout and format caches (keyed by Font address), and
// every TextLayout made with the font.
using FontHandle = std::shared_ptr<const Font>;

// A place a caret may stand in a laid-out line: before the UTF-16 unit index, x pixels from the layout's left.
struct TextCaretStop
{
    std::uint32_t index{};
    float x{};
};

// Immutable shaping/placement result. Atlas locations are resolved only
// when visible glyphs are submitted, so eviction never invalidates it.
class TextLayout final
{
  public:
    ~TextLayout();
    [[nodiscard]] Float2 SizePixels() const noexcept;
    // One stop at each cluster boundary, the start and the end included, left to right; empty unless the
    // layout was made with TextDrawCommand::measureCaretStops.
    [[nodiscard]] std::span<const TextCaretStop> CaretStopsPixels() const noexcept;

    // Only TextRenderSystem makes layouts, as Font::Key.
    class Key final
    {
        friend class TextRenderSystem;
        Key() = default;
    };
    struct Impl;
    // One owner: the TextLayout; sharing is TextLayoutHandle's job.
    TextLayout(Key, std::unique_ptr<Impl> implementation);

  private:
    friend class TextRenderSystem;
    std::unique_ptr<Impl> implementation_;
};
// Shared by the Client, the layout cache (which may evict it while the Client still holds it),
// and Visual2D's per-content text cache.
using TextLayoutHandle = std::shared_ptr<const TextLayout>;

struct TextRenderStatistics
{
    std::size_t layoutCreations{};
    std::size_t glyphRasterizations{};
    std::size_t submittedGlyphs{};
    // Glyphs left blank because the frame already used every atlas page (64).
    std::size_t skippedGlyphs{};
    std::size_t uploadAllocations{};
    std::size_t uploadBytes{};
    std::size_t atlasPages{};
    std::size_t atlasEvictions{};
    // Draw calls recorded for text, one for each batch.
    std::size_t drawCalls{};
    // Lends this object to Borrowed (see BorrowAnchor): the glyph atlas counts into the text system's one.
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    // Last member, so it is checked first when this object goes: no Borrowed may still point at it. Public only so
    // that TextRenderStatistics stays an aggregate; use Borrows(). A copy starts with no borrows.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

struct TextStyle
{
    FontHandle font;
    float fontSizePixels{20.0F};
    Float4 color{1.0F, 1.0F, 1.0F, 1.0F};
    // OpenType/DirectWrite weight, 1..999; 400 is normal, 700 is bold.
    std::uint16_t fontWeight{400};
};

struct TextDrawCommand
{
    Float2 positionPixels{};
    Float2 layoutSizePixels{512.0F, 128.0F};
    // Smaller values are closer to the viewer. Screen UI supplies this
    // from its sorted draw-command order so popup text obeys the same
    // Z-order as its rectangle and image background.
    float depth{};
    // Maps glyph pixel coordinates to final viewport pixel coordinates.
    // Visual2D supplies its hierarchical XYZ transform; ordinary text
    // submissions use the identity default.
    Float4x4 transform{
        1.0F, 0.0F, 0.0F, 0.0F,
        0.0F, 1.0F, 0.0F, 0.0F,
        0.0F, 0.0F, 1.0F, 0.0F,
        0.0F, 0.0F, 0.0F, 1.0F};
    TextHorizontalAlignment horizontalAlignment{
        TextHorizontalAlignment::Leading};
    TextVerticalAlignment verticalAlignment{
        TextVerticalAlignment::Near};
    // Pixel-space {left, top, right, bottom}; empty leaves text unclipped
    // inside the current render target.
    std::optional<Float4> clipRectPixels;
    TextStyle style{};
    // Also measures the layout's caret stops (TextLayout::CaretStopsPixels). Part of the layout's identity.
    bool measureCaretStops{};
};

// Text is submitted while a RenderContext is open. Prepared layouts retain
// shaping; Submit records visible glyph instances. The engine uploads cache
// misses and records the text pass at the end of the frame.
class TextRenderSystem final
{
public:
    TextRenderSystem();
    ~TextRenderSystem();

    TextRenderSystem(const TextRenderSystem&) = delete;
    TextRenderSystem& operator=(const TextRenderSystem&) = delete;

    // A family that is not installed, or a file or bytes that are missing or are not a font, is expected (user
    // content): the Try calls return the reason. The calls without Try throw it as std::runtime_error, for fonts
    // that must exist. A failing DirectWrite throws from both.
    [[nodiscard]] std::variant<FontHandle, std::string> TryLoadSystemFont(
        std::wstring_view familyName);
    [[nodiscard]] std::variant<FontHandle, std::string> TryLoadFontFile(
        const std::filesystem::path& fontFile);
    // Reads a whole font file from memory, without copying it: DirectWrite reads fontBytes whenever it needs a
    // glyph. The caller keeps the bytes alive and unchanged until the returned font and every layout made with
    // it are gone (an executable resource lives as long as the process).
    [[nodiscard]] std::variant<FontHandle, std::string> TryLoadFontMemory(
        std::span<const std::byte> fontBytes);

    [[nodiscard]] TextLayoutHandle CreateLayout(std::wstring_view text, const TextDrawCommand &command);
    // Uses the prepared font/size/alignment; command contributes only
    // origin, transform, color, depth and clip. Handles may outlive LRU entries.
    void Submit(const TextLayoutHandle &layout, const TextDrawCommand &command);
    [[nodiscard]] TextRenderStatistics Statistics() const noexcept;

    void Submit(
        std::wstring_view text,
        const TextDrawCommand& command);

    // Visual2D's renderer borrows the screen's text system for its text.
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept { return borrows_; }

private:
    friend struct TextRenderingBackend;
    struct Impl;
    std::unique_ptr<Impl> implementation_;
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

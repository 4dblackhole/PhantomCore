#include "TextRenderingTests.h"
#include "PhantomCore.h"
#include <Windows.h>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    void Require(bool condition, const char *message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    class TextClient final : public IGameClient
    {
      public:
        explicit TextClient(bool &completed) : completed_(completed)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.renderRateOverrideHz = 120;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            renderer_ = &services.textRendering;
            font_ = renderer_->LoadSystemFont(L"Segoe UI");
            // Fonts that are not there are results, not exceptions.
            Require(std::holds_alternative<std::string>(renderer_->TryLoadFontFile(L"missing-font-file.ttf")),
                    "A missing font file must be returned as a reason.");
            Require(std::holds_alternative<std::string>(renderer_->TryLoadSystemFont(L"No Such Font Family 0x7f")),
                    "An uninstalled font family must be returned as a reason.");
            CheckMemoryFonts();
        }
        bool Update(const UpdateContext &) override
        {
            if (checkedFrames_ < frames_)
            {
                CheckFrame(checkedFrames_, renderer_->Statistics());
                checkedFrames_ = frames_;
            }
            if (checkedFrames_ == 9)
                completed_ = true;
            return checkedFrames_ < 9;
        }
        void Render(const RenderContext &context) override
        {
            TextDrawCommand draw;
            draw.style.font = font_;
            draw.style.fontSizePixels = 16;
            draw.layoutSizePixels = {300, 40};
            draw.positionPixels = {20, 20};
            draw.clipRectPixels = {0, 0, static_cast<float>(context.width), static_cast<float>(context.height)};
            switch (frames_)
            {
            case 0:
                for (int index = 0; index < 2049; ++index)
                    layouts_.push_back(renderer_->CreateLayout(L"Pinned layout " + std::to_wstring(index), draw));
                SubmitPinned(draw);
                break;
            case 1:
                SubmitPinned(draw);
                break;
            case 2:
                draw.clipRectPixels = {20, 20, 80, 60};
                renderer_->Submit(renderer_->CreateLayout(std::wstring(4096, L'W'), draw), draw);
                break;
            case 3:
                for (std::size_t row = 0; row < 32; ++row)
                {
                    std::wstring text;
                    for (std::size_t glyph = 0; glyph < 16; ++glyph)
                        text.push_back(static_cast<wchar_t>(0xAC00U + row * 16 + glyph));
                    draw.positionPixels = {static_cast<float>(row % 4) * 310, static_cast<float>(row / 4) * 40};
                    renderer_->Submit(renderer_->CreateLayout(text, draw), draw);
                }
                break;
            case 4:
            {
                std::wstring text;
                for (std::size_t index = 0; index < 6000; ++index)
                    text.push_back(static_cast<wchar_t>(0xAC00U + index));
                draw.style.fontSizePixels = 64;
                // Intentionally request every glyph for the residency stress test.
                draw.clipRectPixels = {0, 0, 1000000, 1000000};
                large_ = renderer_->CreateLayout(text, draw);
                renderer_->Submit(large_, draw);
                break;
            }
            case 5:
            case 6:
                renderer_->Submit(layouts_.front(), draw);
                break;
            case 7:
                draw.style.fontSizePixels = 64;
                renderer_->Submit(renderer_->CreateLayout(std::wstring(1, static_cast<wchar_t>(0xAC00U + 5999)), draw),
                                  draw);
                break;
            case 8:
            {
                draw.style.fontSizePixels = 64;
                const auto normal = renderer_->CreateLayout(L"WWWW", draw);
                draw.style.fontWeight = 800;
                const auto heavy = renderer_->CreateLayout(L"WWWW", draw);
                Require(normal != heavy && normal->SizePixels().x != heavy->SizePixels().x,
                        "Font weight must select a distinct layout and font format.");
                renderer_->Submit(normal, draw);
                draw.positionPixels.y += 80;
                renderer_->Submit(heavy, draw);
                auto invalid = draw;
                invalid.style.fontWeight = 0;
                bool rejected = false;
                try
                {
                    static_cast<void>(renderer_->CreateLayout(L"WWWW", invalid));
                }
                catch (const std::invalid_argument &)
                {
                    rejected = true;
                }
                Require(rejected, "Invalid graphics weights must be rejected before layout lookup.");
                break;
            }
            }
            ++frames_;
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void Shutdown() noexcept override
        {
        }

      private:
        // A font read from bytes in memory names the family of those bytes; bytes that are empty or are not a
        // font are reasons. The bytes are a member, so they outlive the font made from them.
        void CheckMemoryFonts()
        {
            wchar_t windows[MAX_PATH]{};
            const UINT length = GetWindowsDirectoryW(windows, MAX_PATH);
            Require(length > 0 && length < MAX_PATH, "The Windows folder must be known.");
            std::ifstream file(std::filesystem::path(windows) / L"Fonts" / L"segoeui.ttf", std::ios::binary);
            const std::vector<char> read{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            Require(!read.empty(), "The Segoe UI font file must be readable.");
            memoryFontBytes_.resize(read.size());
            std::memcpy(memoryFontBytes_.data(), read.data(), read.size());

            auto loaded = renderer_->TryLoadFontMemory(memoryFontBytes_);
            Require(std::holds_alternative<FontHandle>(loaded), "Font bytes in memory must load.");
            memoryFont_ = std::get<FontHandle>(std::move(loaded));
            Require(memoryFont_ != nullptr && memoryFont_->FamilyName() == L"Segoe UI",
                    "A memory font must name the family of its bytes.");
            Require(std::holds_alternative<std::string>(renderer_->TryLoadFontMemory({})),
                    "Empty font bytes must be returned as a reason.");
            const std::vector<std::byte> notAFont(256, std::byte{0x5A});
            Require(std::holds_alternative<std::string>(renderer_->TryLoadFontMemory(notAFont)),
                    "Bytes that are not a font must be returned as a reason.");
        }
        void SubmitPinned(const TextDrawCommand &draw)
        {
            for (const auto &layout : layouts_)
                renderer_->Submit(layout, draw);
        }
        void CheckFrame(std::size_t frame, const TextRenderStatistics &stats)
        {
            if (frame >= 5 && stats.atlasEvictions > 0)
                reclaimed_ = true;
            if (frame == 0)
                Require(stats.layoutCreations == 2049, "Initial layouts must be prepared once.");
            if (frame == 1)
                Require(stats.layoutCreations == 0 && stats.glyphRasterizations == 0,
                        "Pinned layouts survive LRU eviction without reshaping or rasterization.");
            if (frame == 2)
                Require(stats.submittedGlyphs > 0 && stats.submittedGlyphs < 32,
                        "Clipped long titles must submit only nearby glyphs.");
            if (frame == 3)
                Require(stats.glyphRasterizations == 512 && stats.uploadAllocations == 1,
                        "512 CJK glyphs must share one upload allocation.");
            // Glyphs of several atlas pages are one draw: a draw for every page made a screen's text many
            // small draws, and that load hung a GPU.
            if (stats.submittedGlyphs > 0)
            {
                // One draw for each block of 64 atlas pages, whatever order the glyphs came in.
                Require(stats.drawCalls <= (stats.atlasPages + 63) / 64,
                        "A batch must be at most one draw for each block of 64 atlas pages.");
                severalPagesInOneDraw_ = severalPagesInOneDraw_ || (stats.atlasPages > 1 && stats.drawCalls == 1);
            }
            if (frame == 8)
                Require(severalPagesInOneDraw_, "The test must draw from an atlas of several pages in one draw.");
            if (frame == 4)
                Require(stats.atlasPages > 16, "Current glyphs may exceed the soft atlas budget.");
            if (frame == 6)
                Require(stats.atlasPages <= 16 && reclaimed_,
                        "Unused overflow pages must be reclaimed after their fences.");
            if (frame == 7)
                Require(stats.glyphRasterizations == 1,
                        "An evicted glyph must be regenerated instead of using an old UV.");
            if (frame == 8)
                Require(stats.layoutCreations == 2 && stats.glyphRasterizations == 2,
                        "Different weights must not share glyph coverage or layout cache entries.");
            std::cout << "Text frame " << frame << ": layouts=" << stats.layoutCreations
                      << ", glyphs=" << stats.submittedGlyphs << ", raster=" << stats.glyphRasterizations
                      << ", uploads=" << stats.uploadAllocations << ", pages=" << stats.atlasPages
                      << ", evictions=" << stats.atlasEvictions << ", draws=" << stats.drawCalls << '\n';
        }
        bool &completed_;
        bool severalPagesInOneDraw_{};
        TextRenderSystem *renderer_{};
        FontHandle font_;
        // Declared before memoryFont_, so the font goes first and never outlives the bytes it borrows.
        std::vector<std::byte> memoryFontBytes_;
        FontHandle memoryFont_;
        std::vector<TextLayoutHandle> layouts_;
        TextLayoutHandle large_;
        std::size_t frames_{}, checkedFrames_{};
        bool reclaimed_{};
    };
} // namespace

int TestTextRendering()
{
    bool completed = false;
    GraphicsDiagnostics diagnostics;
    const int result = RunWithGraphicsDiagnostics(std::make_unique<TextClient>(completed), diagnostics);
    if (diagnostics.status == GraphicsDiagnostics::Status::ReadFailed)
    {
        std::cerr << "Could not read graphics diagnostics.\n";
        return EXIT_FAILURE;
    }
    for (const auto &message : diagnostics.messages)
        std::cerr << message.description << '\n';
    if (!diagnostics.messages.empty())
        return EXIT_FAILURE;
    if (diagnostics.status == GraphicsDiagnostics::Status::Collected)
        std::cout << "Graphics diagnostics: no error/corruption messages.\n";
    else
        std::cout << "Graphics diagnostics: unavailable.\n";
    return result == EXIT_SUCCESS && completed ? EXIT_SUCCESS : EXIT_FAILURE;
}

#include "TextBoundaryTests.h"
#include "PhantomCore.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr float NotANumber = std::numeric_limits<float>::quiet_NaN();
    constexpr float Infinite = std::numeric_limits<float>::infinity();

    void Require(const bool condition, const std::string &message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }
    template <typename Exception, typename Function> void Throws(const std::string &what, Function function)
    {
        try
        {
            function();
        }
        catch (const Exception &)
        {
            return;
        }
        throw std::runtime_error(what + " must be refused.");
    }

    // Each step draws one frame and then checks that frame's statistics.
    struct Step
    {
        std::string name;
        std::function<void(const RenderContext &)> draw;
        std::function<void(const TextRenderStatistics &)> check;
    };

    // Prints what ends a run inside the engine, for example while it records the frame.
    class ErrorSink final : public IEngineDiagnosticSink
    {
      public:
        void OnEngineRecord(std::string_view) noexcept override {}
        void OnGraphicsDeviceLost(const GraphicsDeviceLossReport &) noexcept override { std::cerr << "device lost" << std::endl; }
        FatalErrorPresentation OnFatalError(const std::string_view message) noexcept override
        {
            std::cerr << message << std::endl;
            return FatalErrorPresentation::Handled;
        }
        void OnMainLoopStalled(const MainLoopStallReport &) noexcept override {}
        void OnMainLoopResumed(double) noexcept override {}
    };

    class BoundaryClient final : public IGameClient
    {
      public:
        BoundaryClient(bool &completed, ErrorSink &sink) : completed_(completed), sink_(sink) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.renderRateOverrideHz = 120;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.diagnostics.sink = &sink_;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            text_ = &services.textRendering;
            font_ = text_->LoadSystemFont(L"Segoe UI");
            Throws<std::logic_error>("Text outside a frame", [&] { text_->Submit(L"A", Command()); });
            AddRefusals();
            AddStrings();
            AddSizes();
            AddClips();
            AddLayoutCacheLimit();
        }
        bool Update(const UpdateContext &) override
        {
            if (checked_ < drawn_)
            {
                const auto statistics = text_->Statistics();
                Named([&] { steps_[checked_].check(statistics); });
                std::cout << "Text boundary: " << steps_[checked_].name << " (glyphs " << statistics.submittedGlyphs << ", pages "
                          << statistics.atlasPages << ", draws " << statistics.drawCalls << ")\n";
                checked_ = drawn_;
            }
            completed_ = checked_ == steps_.size();
            return !completed_;
        }
        void Render(const RenderContext &context) override
        {
            if (drawn_ == steps_.size() || drawn_ != checked_)
                return;
            Named([&] { steps_[drawn_].draw(context); });
            ++drawn_;
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

      private:
        // Says which step failed before the engine ends the run.
        template <typename Function> void Named(Function function) const
        {
            try
            {
                function();
            }
            catch (const std::exception &error)
            {
                std::cerr << steps_[checked_].name << ": " << error.what() << '\n';
                throw;
            }
        }
        [[nodiscard]] TextDrawCommand Command(const float size = 16.0F) const
        {
            TextDrawCommand command;
            command.style.font = font_;
            command.style.fontSizePixels = size;
            return command;
        }
        void Add(std::string name, std::function<void(const RenderContext &)> draw, std::function<void(const TextRenderStatistics &)> check)
        {
            steps_.push_back({std::move(name), std::move(draw), std::move(check)});
        }

        // Values the header refuses. The text after a refusal still draws.
        void AddRefusals()
        {
            Add("refused values", [this](const RenderContext &) {
                for (const float size : {0.0F, -1.0F, NotANumber, Infinite})
                    Throws<std::invalid_argument>("A font size of " + std::to_string(size), [&] { text_->Submit(L"A", Command(size)); });
                for (const float length : {0.0F, -1.0F, NotANumber, Infinite})
                {
                    auto command = Command();
                    command.layoutSizePixels = {length, 10.0F};
                    Throws<std::invalid_argument>("A layout width of " + std::to_string(length), [&] { text_->Submit(L"A", command); });
                    command.layoutSizePixels = {10.0F, length};
                    Throws<std::invalid_argument>("A layout height of " + std::to_string(length), [&] { text_->Submit(L"A", command); });
                }
                for (const std::uint16_t weight : {std::uint16_t{0}, std::uint16_t{1000}})
                {
                    auto command = Command();
                    command.style.fontWeight = weight;
                    Throws<std::invalid_argument>("A weight of " + std::to_string(weight), [&] { text_->Submit(L"A", command); });
                }
                auto noFont = Command();
                noFont.style.font = nullptr;
                Throws<std::invalid_argument>("Text without a font", [&] { text_->Submit(L"A", noFont); });
                Throws<std::invalid_argument>("An empty layout handle", [&] { text_->Submit(TextLayoutHandle{}, Command()); });
                text_->Submit(L"ABC", Command());
            }, [](const TextRenderStatistics &statistics) { Require(statistics.submittedGlyphs == 3, "Text after refusals must draw."); });
            Add("lowest and highest weight", [this](const RenderContext &) {
                for (const std::uint16_t weight : {std::uint16_t{1}, std::uint16_t{999}})
                {
                    auto command = Command();
                    command.style.fontWeight = weight;
                    text_->Submit(L"A", command);
                }
            }, [](const TextRenderStatistics &statistics) { Require(statistics.submittedGlyphs == 2, "Weights 1 and 999 must draw."); });
        }

        void AddStrings()
        {
            Add("text without ink", [this](const RenderContext &) {
                for (const auto *text : {L"", L" ", L"\n\n\n", L"\t\r\n", L"　​ "})
                    text_->Submit(text, Command());
            }, [](const TextRenderStatistics &statistics) { Require(statistics.submittedGlyphs == 0, "Text without ink draws no glyph."); });
            // Broken or unusual text must not fail; what a font draws for it is not checked.
            const std::vector<std::wstring> strings{
                std::wstring(1, wchar_t{0xD800}), std::wstring(1, wchar_t{0xDC00}), std::wstring{wchar_t{0xDC00}, wchar_t{0xD800}},
                std::wstring(3, L'\0'), std::wstring(1, wchar_t{0xFFFF}), L"á̂̃̄", L"e" + std::wstring(200, wchar_t{0x0301}),
                L"مرحبا", L"abc שלום def", L"สวัสดี",
                L"नमस्ते", L"\xD83D\xDE00\xD83D\xDC68\x200D\xD83D\xDC69\x200D\xD83D\xDC67", L"\x1\x2\x7F\x80",
                L"‮abc‬", L"가각", std::wstring(2000, L'\n') + L"end"};
            Add("unusual text", [this, strings](const RenderContext &) {
                for (const auto &text : strings)
                {
                    const auto layout = text_->CreateLayout(text, Command());
                    const auto size = layout->SizePixels();
                    Require(std::isfinite(size.x) && std::isfinite(size.y), "A layout of unusual text must have a finite size.");
                    text_->Submit(layout, Command());
                }
            }, [](const TextRenderStatistics &statistics) { Require(statistics.drawCalls <= 1, "Unusual text stays one draw."); });
            Add("one string of 100,000 letters", [this](const RenderContext &) {
                text_->Submit(std::wstring(100'000, L'A'), Command());
            }, [](const TextRenderStatistics &statistics) {
                Require(statistics.submittedGlyphs == 100'000 && statistics.drawCalls == 1, "A long unclipped string is one draw of all its glyphs.");
            });
        }

        void AddSizes()
        {
            Add("tiny fonts", [this](const RenderContext &) {
                for (const float size : {std::numeric_limits<float>::denorm_min(), 1e-6F, 0.01F, 0.5F, 1.0F})
                    text_->Submit(L"A", Command(size));
            }, [](const TextRenderStatistics &statistics) { Require(statistics.atlasPages >= 1, "Tiny fonts must not fail."); });
            for (const float size : {64.0F, 128.0F, 255.0F, 256.0F, 257.0F, 512.0F, 700.0F})
                Add("size " + std::to_string(static_cast<int>(size)), [this, size](const RenderContext &) { text_->Submit(L"W\uAC00", Command(size)); },
                    [](const TextRenderStatistics &statistics) { Require(statistics.submittedGlyphs == 2, "Both letters must draw up to 700 pixels."); });
            // Past some size DirectWrite gives a glyph no bitmap (about 800 pixels for Hangul, 908 for W): it draws nothing.
            for (const float size : {800.0F, 908.0F, 2000.0F, 50'000.0F})
                Add("size " + std::to_string(static_cast<int>(size)), [this, size](const RenderContext &) { text_->Submit(L"\uAC00", Command(size)); },
                    [](const TextRenderStatistics &statistics) { Require(statistics.submittedGlyphs == 0, "A glyph without a bitmap draws nothing."); });
            AddWidestGlyph();
        }

        // A long dash has a small bitmap that is wider than an atlas page from some size on. It is refused without
        // making a page for it, and text after it still draws.
        void AddWidestGlyph()
        {
            constexpr int firstSize = 900, lastSize = 1200;
            Add("glyphs about as wide as an atlas page", [this](const RenderContext &) {
                std::size_t drawn = 0, refused = 0;
                for (int size = firstSize; size <= lastSize; ++size)
                {
                    const auto before = text_->Statistics();
                    try
                    {
                        text_->Submit(L"\u2014", Command(static_cast<float>(size)));
                        Require(refused == 0, "A wider glyph must not fit after a narrower one did not.");
                        ++drawn;
                    }
                    catch (const std::runtime_error &error)
                    {
                        Require(std::string(error.what()).find("larger than the glyph atlas") != std::string::npos, error.what());
                        Require(text_->Statistics().atlasPages == before.atlasPages, "A refused glyph must not make an atlas page.");
                        ++refused;
                    }
                }
                Require(drawn > 0 && refused > 0, "The sizes must reach both sides of the atlas page's width.");
                std::cout << "  dash drawn up to " << firstSize + static_cast<int>(drawn) - 1 << " pixels\n";
                text_->Submit(L"ABC", Command());
            }, [](const TextRenderStatistics &statistics) { Require(statistics.submittedGlyphs > 3, "Text after a refused glyph must draw."); });
        }

        void AddClips()
        {
            Add("clips that show nothing", [this](const RenderContext &) {
                for (const Float4 clip : {Float4{0, 0, 0, 0}, Float4{50, 50, 10, 10}, Float4{NotANumber, NotANumber, NotANumber, NotANumber},
                                          Float4{5000, 5000, 6000, 6000}})
                {
                    auto command = Command();
                    command.clipRectPixels = clip;
                    text_->Submit(L"ABC", command);
                }
            }, [](const TextRenderStatistics &statistics) { Require(statistics.submittedGlyphs == 0, "An empty clip draws no glyph."); });
            Add("unusual places and colours", [this](const RenderContext &) {
                for (const float value : {0.0F, 1e30F, -1e30F, NotANumber, Infinite, -Infinite})
                {
                    auto command = Command();
                    command.positionPixels = {value, value};
                    text_->Submit(L"A", command);
                    command = Command();
                    command.style.color = {value, value, value, value};
                    command.depth = value;
                    text_->Submit(L"A", command);
                    command = Command();
                    command.transform.m[0][0] = command.transform.m[1][1] = value;
                    text_->Submit(L"A", command);
                }
            }, [](const TextRenderStatistics &statistics) { Require(statistics.drawCalls <= 1, "Unusual values stay one draw."); });
        }

        // The cache keeps 2,048 layouts: that many strings in turn are made once, one more is made every time.
        void AddLayoutCacheLimit()
        {
            constexpr std::size_t limit = 2048;
            const auto create = [this](const std::size_t count, const wchar_t *name) {
                for (std::size_t index = 0; index < count; ++index)
                    static_cast<void>(text_->CreateLayout(name + std::to_wstring(index), Command()));
            };
            Add("2,048 layouts made", [create](const RenderContext &) { create(limit, L"a"); },
                [](const TextRenderStatistics &statistics) { Require(statistics.layoutCreations == limit, "Every new layout is made."); });
            Add("2,048 layouts kept", [create](const RenderContext &) { create(limit, L"a"); },
                [](const TextRenderStatistics &statistics) { Require(statistics.layoutCreations == 0, "2,048 layouts stay in the cache."); });
            Add("2,049 layouts made", [create](const RenderContext &) { create(limit + 1, L"b"); },
                [](const TextRenderStatistics &statistics) { Require(statistics.layoutCreations == limit + 1, "Every new layout is made."); });
            Add("2,049 layouts do not fit", [create](const RenderContext &) { create(limit + 1, L"b"); },
                [](const TextRenderStatistics &statistics) {
                    Require(statistics.layoutCreations == limit + 1, "One layout past the limit, asked in turn, always finds the oldest one gone.");
                });
        }

        bool &completed_;
        ErrorSink &sink_; // The caller's, alive until the run ends.
        TextRenderSystem *text_{}; // The engine's, alive until Shutdown.
        FontHandle font_;
        std::vector<Step> steps_;
        std::size_t drawn_{}, checked_{};
    };
} // namespace

int TestTextBoundaries()
{
    bool completed = false;
    ErrorSink sink;
    GraphicsDiagnostics diagnostics;
    int result = EXIT_FAILURE;
    try
    {
        result = RunWithGraphicsDiagnostics(std::make_unique<BoundaryClient>(completed, sink), diagnostics);
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    if (diagnostics.status == GraphicsDiagnostics::Status::ReadFailed)
    {
        std::cerr << "Could not read graphics diagnostics.\n";
        return EXIT_FAILURE;
    }
    for (const auto &message : diagnostics.messages)
        std::cerr << message.description << '\n';
    if (!diagnostics.messages.empty())
        return EXIT_FAILURE;
    std::cout << (diagnostics.status == GraphicsDiagnostics::Status::Collected ? "Graphics diagnostics: no error/corruption messages.\n"
                                                                               : "Graphics diagnostics: unavailable.\n");
    return result == EXIT_SUCCESS && completed ? EXIT_SUCCESS : EXIT_FAILURE;
}

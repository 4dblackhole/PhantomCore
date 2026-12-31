#include "TextBoundaryTests.h"
#include "ContractCases.h"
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
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr float NotANumber = std::numeric_limits<float>::quiet_NaN();
    constexpr float LargestImage = 160.0F; // 120 points.
    constexpr std::size_t LabelLimit = 1000;
    constexpr float Infinite = std::numeric_limits<float>::infinity();

    void Require(const bool condition, const std::string &message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }
    // The values the text system refuses: each ends the program as a broken contract (Visual2D and the game make
    // text styles from constants and their layout), so each is checked in a child process.
    struct TextRefusal
    {
        std::string_view kind;
        std::string_view what;
    };
    constexpr std::string_view SizeRefused = "Text font size must be positive and finite.";
    constexpr std::string_view LayoutRefused = "Text layout size must be positive and finite.";
    constexpr std::string_view WeightRefused = "Text font weight must be in 1..999.";
    constexpr std::array<TextRefusal, 17> TextRefusals{{
        {"size-zero", SizeRefused}, {"size-negative", SizeRefused}, {"size-nan", SizeRefused},
        {"size-infinite", SizeRefused}, {"width-zero", LayoutRefused}, {"width-negative", LayoutRefused},
        {"width-nan", LayoutRefused}, {"width-infinite", LayoutRefused}, {"height-zero", LayoutRefused},
        {"height-negative", LayoutRefused}, {"height-nan", LayoutRefused}, {"height-infinite", LayoutRefused},
        {"weight-zero", WeightRefused}, {"weight-1000", WeightRefused},
        {"no-font", "TextStyle requires a valid FontHandle."}, {"empty-layout", "A prepared text layout is required."},
        {"outside-frame", "Text submission requires an open frame."},
    }};
    // The refused value of a kind: "size-nan" is NaN, and so on.
    [[nodiscard]] float RefusedValue(const std::string_view kind)
    {
        if (kind.ends_with("-negative"))
            return -1.0F;
        if (kind.ends_with("-nan"))
            return NotANumber;
        return kind.ends_with("-infinite") ? Infinite : 0.0F;
    }

    // A headless engine that submits one refused text command: in Initialize for "outside-frame", else in its first
    // frame. FailContract ends it; a run that ends normally did not refuse the value.
    class RefusedTextClient final : public IGameClient
    {
      public:
        explicit RefusedTextClient(const std::string_view refusal) : refusal_(refusal) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            text_ = services.textRendering.Get();
            font_ = std::get<FontHandle>(text_->TryLoadSystemFont(L"Segoe UI"));
            if (refusal_ == "outside-frame")
                text_->Submit(L"A", Command());
        }
        bool Update(const UpdateContext &) override { return frames_ < 2; }
        void Render(const RenderContext &) override
        {
            ++frames_;
            auto command = Command();
            const float value = RefusedValue(refusal_);
            if (refusal_.starts_with("size-"))
                command.style.fontSizePixels = value;
            else if (refusal_.starts_with("width-"))
                command.layoutSizePixels = {value, 10.0F};
            else if (refusal_.starts_with("height-"))
                command.layoutSizePixels = {10.0F, value};
            else if (refusal_ == "weight-zero")
                command.style.fontWeight = 0;
            else if (refusal_ == "weight-1000")
                command.style.fontWeight = 1000;
            else if (refusal_ == "no-font")
                command.style.font = nullptr;
            else if (refusal_ == "layout-weight-zero")
            {
                command.style.fontWeight = 0;
                static_cast<void>(text_->CreateLayout(L"WWWW", command));
            }
            if (refusal_ == "empty-layout")
                text_->Submit(TextLayoutHandle{}, command);
            else
                text_->Submit(L"A", command);
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

      private:
        [[nodiscard]] TextDrawCommand Command() const
        {
            TextDrawCommand command;
            command.style.font = font_;
            command.style.fontSizePixels = 16.0F;
            return command;
        }
        std::string refusal_;
        TextRenderSystem *text_{}; // The engine's, alive until Shutdown.
        FontHandle font_;
        int frames_{};
    };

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
        void OnEngineRecord(const std::string_view line) noexcept override
        {
            if (line.starts_with("text: every glyph atlas page"))
                ++skippedGlyphLines;
            if (line.starts_with("Visual2D font not loaded"))
                ++fontNotLoadedLines;
        }
        std::size_t skippedGlyphLines{};
        std::size_t fontNotLoadedLines{};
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
            text_ = services.textRendering.Get();
            visuals_ = services.visual2DRendering.Get();
            font_ = std::get<FontHandle>(text_->TryLoadSystemFont(L"Segoe UI"));
            AddRefusals();
            AddStrings();
            AddSizes();
            AddClips();
            AddLayoutCacheLimit();
            AddFullAtlas();
            AddLabels();
            AddFontNotLoaded();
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

        // The refused values end the program (checked in child processes before this run); ordinary text draws.
        void AddRefusals()
        {
            Add("ordinary text", [this](const RenderContext &) { text_->Submit(L"ABC", Command()); },
                [](const TextRenderStatistics &statistics) {
                    Require(statistics.submittedGlyphs == 3, "Text must draw.");
                });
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
            // DirectWrite gives a glyph no bitmap past some size (about 800 pixels for Hangul), so larger text enlarges
            // the image of the largest size that is made.
            for (const float size : {800.0F, 908.0F, 2000.0F, 50'000.0F})
                Add("size " + std::to_string(static_cast<int>(size)), [this, size](const RenderContext &) { text_->Submit(L"\uAC00", Command(size)); },
                    [](const TextRenderStatistics &statistics) {
                        Require(statistics.submittedGlyphs == 1 && statistics.glyphRasterizations == 0,
                                "Every size past the largest image draws that image.");
                    });
            Add("the largest image and one size below it", [this](const RenderContext &) {
                text_->Submit(L"Q", Command(LargestImage));
                text_->Submit(L"Q", Command(LargestImage + 0.5F));
                text_->Submit(L"Q", Command(LargestImage - 0.5F));
            }, [](const TextRenderStatistics &statistics) {
                Require(statistics.submittedGlyphs == 3 && statistics.glyphRasterizations == 2,
                        "Sizes share an image from the largest one on, and not below it.");
            });
            // At any size a dash was wider than an atlas page before; now its image is enlarged.
            Add("glyphs wider than an atlas page", [this](const RenderContext &) {
                for (const float size : {900.0F, 1200.0F, 5000.0F})
                    text_->Submit(L"\u2014", Command(size));
            }, [](const TextRenderStatistics &statistics) { Require(statistics.submittedGlyphs == 3, "A glyph wider than a page must draw."); });
        }

        // A frame that needs more glyphs than the atlas can ever hold leaves the rest blank and goes on.
        void AddFullAtlas()
        {
            constexpr std::size_t glyphs = 4000;
            static constexpr std::size_t MaximumPages = 64, BudgetPages = 16;
            const auto syllables = [](const std::size_t first, const std::size_t count) {
                std::wstring text;
                for (std::size_t index = first; index < first + count; ++index)
                    text.push_back(static_cast<wchar_t>(0xAC00 + index));
                return text;
            };
            const auto everything = [this, syllables](const RenderContext &) { text_->Submit(syllables(0, glyphs), Command(LargestImage)); };
            const auto full = [](const TextRenderStatistics &statistics) {
                Require(statistics.atlasPages == MaximumPages, "The atlas stops at its page limit.");
                Require(statistics.skippedGlyphs > 0 && statistics.submittedGlyphs + statistics.skippedGlyphs == glyphs,
                        "What finds no page stays blank, and only that.");
                Require(statistics.drawCalls == 1, "A full atlas is still one draw.");
            };
            Add("more glyphs than the atlas holds", everything, [this, full](const TextRenderStatistics &statistics) {
                full(statistics);
                Require(statistics.glyphRasterizations <= statistics.submittedGlyphs + 1,
                        "After the first glyph without room no further glyph is made in that frame.");
                skipped_ = statistics.skippedGlyphs;
            });
            Add("the same glyphs again", everything, [this, full](const TextRenderStatistics &statistics) {
                full(statistics);
                Require(statistics.skippedGlyphs == skipped_ && statistics.glyphRasterizations <= 1,
                        "The pages in use are kept, so the same glyphs draw.");
            });
            // The GPU may still read the pages of the frame before, so new glyphs can wait for one frame.
            Add("nothing", [](const RenderContext &) {}, [](const TextRenderStatistics &) {});
            Add("nothing again", [](const RenderContext &) {}, [](const TextRenderStatistics &statistics) {
                Require(statistics.atlasPages <= BudgetPages, "The pages past the budget are given back.");
            });
            Add("a glyph that stayed blank", [this, syllables](const RenderContext &) { text_->Submit(syllables(glyphs - 1, 1), Command(LargestImage)); },
                [](const TextRenderStatistics &statistics) {
                    Require(statistics.submittedGlyphs == 1 && statistics.skippedGlyphs == 0 && statistics.glyphRasterizations == 1,
                            "A glyph that stayed blank draws once there is room.");
                });
            Add("the atlas again full", everything, full);
            Add("text right after it", [this](const RenderContext &) { text_->Submit(L"ABC", Command()); }, [](const TextRenderStatistics &) {});
            Add("text two frames after it", [this](const RenderContext &) { text_->Submit(L"ABC", Command()); },
                [this](const TextRenderStatistics &statistics) {
                    Require(statistics.submittedGlyphs == 3 && statistics.skippedGlyphs == 0, "Text after a full atlas must draw.");
                    Require(sink_.skippedGlyphLines == 1, "A run says once that glyphs were not drawn.");
                });
        }

        // Labels of a screen Canvas: one set of glyph images for every window size, and a limit on the text drawn.
        void AddLabels()
        {
            label_ = &CreateLabel(canvas_.Root(), {-630, 290, 1200, 60}, L"Window \uD06C\uAE30 123", "Label");
            label_->GetComponent<TextVisualComponent>()->SetFontSize(24);
            const auto window = [this](const std::string &name, const Size size, const std::size_t madeLayouts) {
                Add("window " + name, [this, size](const RenderContext &context) {
                    canvas_.SetViewportSize(size);
                    visuals_->SubmitScreen(canvas_, context);
                }, [this, madeLayouts](const TextRenderStatistics &statistics) {
                    Require(statistics.submittedGlyphs > 0, "The label must draw in every window.");
                    Require(statistics.layoutCreations == madeLayouts, "Another window size makes no new layout.");
                    Require(madeLayouts != 0 || statistics.glyphRasterizations == 0, "Another window size makes no new glyph image.");
                    const auto measured = label_->GetComponent<TextVisualComponent>()->MeasuredSize();
                    if (!measured || measured->width <= 0)
                        throw std::runtime_error("The label must be measured.");
                    Require(!labelWidth_ || *labelWidth_ == measured->width, "The measured logical size is the same in every window.");
                    labelWidth_ = measured->width;
                });
            };
            window("1920x1080", {1920, 1080}, 1);
            window("1280x720", {1280, 720}, 0);
            window("640x360", {640, 360}, 0);
            window("2560x1440", {2560, 1440}, 0);
            window("3840x2160", {3840, 2160}, 0);
            window("2560x1080", {2560, 1080}, 0);

            const auto text = [this](const std::string &name, std::wstring value, const std::size_t drawn) {
                Add(name, [this, value = std::move(value)](const RenderContext &context) {
                    canvas_.SetViewportSize({1920, 1080});
                    label_->SetBounds({-630, 290, 1.0e6F, 60});
                    label_->GetComponent<TextVisualComponent>()->SetText(value);
                    visuals_->SubmitScreen(canvas_, context);
                }, [this, drawn](const TextRenderStatistics &) {
                    const auto measured = label_->GetComponent<TextVisualComponent>()->MeasuredSize();
                    if (!measured)
                        throw std::runtime_error("The label must be measured.");
                    if (drawn == 999)
                        widthOf999_ = measured->width;
                    if (drawn == 1000)
                        widthOf1000_ = measured->width;
                    if (drawn == LabelLimit + 1)
                        Require(measured->width == widthOf1000_, "A longer label is drawn up to its limit.");
                    if (drawn == LabelLimit + 2)
                        Require(measured->width == widthOf999_, "A cut never splits a surrogate pair.");
                });
            };
            text("a label of 999 units", std::wstring(999, L'A'), 999);
            text("a label of 1,000 units", std::wstring(1000, L'A'), 1000);
            text("a label of 1,001 units", std::wstring(1001, L'A'), LabelLimit + 1);
            text("a label of a million units", std::wstring(1'000'000, L'A'), LabelLimit + 1);
            text("a surrogate pair across the limit", std::wstring(999, L'A') + L"\U0001D11E" + std::wstring(10, L'A'), LabelLimit + 2);
        }

        // A label whose font does not load: one diagnostics line, no glyphs, the run goes on (twice: not read again).
        void AddFontNotLoaded()
        {
            auto &label = CreateLabel(missingFontCanvas_.Root(), {-630, 290, 1200, 60}, L"ABC", "Missing font");
            label.GetComponent<TextVisualComponent>()->SetFont({TextFontSource::System, L"PhantomCore No Such Family"});
            for (const std::string_view frame : {"first", "second"})
                Add("a font that does not load, " + std::string(frame) + " frame", [this](const RenderContext &context) {
                    missingFontCanvas_.SetViewportSize({1920, 1080});
                    visuals_->SubmitScreen(missingFontCanvas_, context);
                }, [this](const TextRenderStatistics &statistics) {
                    Require(statistics.submittedGlyphs == 0, "Text of a font that does not load is not drawn.");
                    Require(sink_.fontNotLoadedLines == 1, "A font that does not load is reported once.");
                });
            Add("text after a font that does not load", [this](const RenderContext &) { text_->Submit(L"ABC", Command()); },
                [](const TextRenderStatistics &statistics) {
                    Require(statistics.submittedGlyphs == 3, "Text must draw after a font that does not load.");
                });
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
        Visual2DRenderSystem *visuals_{}; // The engine's, alive until Shutdown.
        Visual2DCanvas canvas_{{1280, 720}};
        Visual2DCanvas missingFontCanvas_{{1280, 720}};
        Visual2DNode *label_{}; // canvas_'s.
        std::optional<float> labelWidth_;
        float widthOf999_{}, widthOf1000_{};
        std::size_t skipped_{};
        FontHandle font_;
        std::vector<Step> steps_;
        std::size_t drawn_{}, checked_{};
    };
} // namespace

std::span<const ContractCase> TextContractCases()
{
    // The refusals of TextRefusals, and the weight refused by a prepared layout (TestTextRendering checks that one).
    static const std::vector<ContractCase> cases = [] {
        std::vector<ContractCase> made;
        const auto add = [&made](const std::string_view kind, const std::string_view what) {
            made.emplace_back("text:" + std::string(kind), what,
                              [kind] { return Run(std::make_unique<RefusedTextClient>(kind)); });
        };
        for (const auto &refusal : TextRefusals)
            add(refusal.kind, refusal.what);
        add("layout-weight-zero", WeightRefused);
        return made;
    }();
    return cases;
}

int TestTextBoundaries()
{
    for (const auto &refusal : TextRefusals)
        if (!BreaksContract("text:" + std::string(refusal.kind)))
            return EXIT_FAILURE;
    std::cout << "Text boundary: " << TextRefusals.size() << " refused values each end the program.\n";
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

#include "TextStress.h"

#include <Windows.h>
#include <Psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <future>
#include <optional>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr wchar_t FirstSyllable = 0xAC00;
    constexpr std::size_t SyllableCount = 11172;
    // The largest image the engine makes of a glyph: a few dozen of them fill an atlas page, and a peak past about
    // 2,000 fills every page the atlas may have.
    constexpr float PageGlyphSize = 160.0F;
    constexpr std::size_t GlyphsAddedPerFrame = 8;
    constexpr std::size_t MassLineGlyphs = 1000;
    constexpr std::size_t MassFirstGlyphs = 10'000;
    constexpr double MassStepSeconds = 3.0;
    constexpr std::size_t LabelCount = 400;
    constexpr double ReferenceSeconds = 2.0;
    constexpr std::uint32_t ReferenceWidth = 600, ReferenceHeight = 80;
    constexpr Float4 StressClip{0.0F, static_cast<float>(ReferenceHeight), 1.0e6F, 1.0e6F};

    // A small generator with the same numbers in every run.
    class Numbers final
    {
      public:
        std::uint32_t Next(const std::uint32_t limit)
        {
            state_ = state_ * 1664525U + 1013904223U;
            return (state_ >> 8U) % limit;
        }

      private:
        std::uint32_t state_{20261203U};
    };

    struct ProcessUse
    {
        std::size_t privateMegabytes{};
        DWORD handles{};
    };
    ProcessUse ReadProcessUse()
    {
        ProcessUse use;
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters), sizeof(counters)))
            use.privateMegabytes = counters.PrivateUsage / (1024 * 1024);
        GetProcessHandleCount(GetCurrentProcess(), &use.handles);
        return use;
    }

    // One kind of load. The client asks for the next frame's text.
    class ITextLoad
    {
      public:
        virtual ~ITextLoad() = default;
        virtual void Initialize(const EngineServices &, FontHandle) {}
        virtual void Update(double) {}
        virtual void Render(const RenderContext &context, double seconds) = 0;
        [[nodiscard]] virtual std::string State() const = 0;
    };

    TextDrawCommand Command(const FontHandle &font, const float size)
    {
        TextDrawCommand command;
        command.style.font = font;
        command.style.fontSizePixels = size;
        command.layoutSizePixels = {4096.0F, 4096.0F};
        command.clipRectPixels = StressClip;
        return command;
    }

    // Grows the glyph atlas page by page to the peak, holds it, then draws almost nothing: first only the glyph on
    // the newest page, then nothing at all. Repeats, so pages are made and released again and again.
    class PagesLoad final : public ITextLoad
    {
      public:
        explicit PagesLoad(const std::size_t peak) : peak_((std::min)(peak, SyllableCount)) {}
        void Initialize(const EngineServices &services, FontHandle font) override
        {
            text_ = services.textRendering.Get();
            font_ = std::move(font);
        }
        void Render(const RenderContext &context, const double seconds) override
        {
            Advance(seconds);
            for (std::size_t index = first_; index < last_; ++index)
                Draw(context, index);
        }
        [[nodiscard]] std::string State() const override { return phaseName_ + " " + std::to_string(last_ - first_) + " page glyphs"; }

      private:
        static constexpr double HoldSeconds = 8.0;
        void Advance(const double seconds)
        {
            if (growing_)
            {
                phaseName_ = "grow";
                last_ = (std::min)(peak_, last_ + GlyphsAddedPerFrame);
                first_ = 0;
                if (last_ != peak_)
                    return;
                growing_ = false;
                heldFrom_ = seconds;
            }
            const double held = seconds - heldFrom_;
            if (held < HoldSeconds)
            {
                phaseName_ = "peak";
                return;
            }
            if (held < 2 * HoldSeconds)
            {
                phaseName_ = "newest page only";
                first_ = peak_ - 1;
                return;
            }
            phaseName_ = "nothing";
            first_ = last_ = peak_;
            if (held >= 3 * HoldSeconds)
            {
                growing_ = true;
                last_ = 0;
                layouts_.clear();
            }
        }
        void Draw(const RenderContext &context, const std::size_t index)
        {
            while (layouts_.size() <= index)
                layouts_.push_back(text_->CreateLayout(std::wstring(1, static_cast<wchar_t>(FirstSyllable + layouts_.size())),
                                                       Command(font_, PageGlyphSize)));
            // Shrunk, so that every page is really sampled on screen.
            constexpr float scale = 0.03F, cell = 22.0F;
            const std::size_t columns = (std::max)(std::size_t{1}, static_cast<std::size_t>(static_cast<float>(context.width) / cell));
            const float rows = (std::max)(1.0F, (static_cast<float>(context.height) - ReferenceHeight) / cell);
            auto command = Command(font_, PageGlyphSize);
            const float row = static_cast<float>((index / columns) % static_cast<std::size_t>(rows));
            command.transform = {scale, 0, 0, 0, 0, scale, 0, 0, 0, 0, 1, 0,
                                 static_cast<float>(index % columns) * cell, static_cast<float>(ReferenceHeight) + row * cell, 0, 1};
            context.textRendering->Submit(layouts_[index], command);
        }

        std::size_t peak_;
        TextRenderSystem *text_{}; // The engine's, alive until Shutdown.
        FontHandle font_;
        std::vector<TextLayoutHandle> layouts_;
        std::size_t first_{}, last_{};
        bool growing_{true};
        double heldFrom_{};
        std::string phaseName_{"grow"};
    };

    // Draws the same few small glyphs a doubling number of times in one frame, up to the peak, then none.
    class MassLoad final : public ITextLoad
    {
      public:
        explicit MassLoad(const std::size_t peak) : peak_(peak) {}
        void Initialize(const EngineServices &services, FontHandle font) override
        {
            font_ = std::move(font);
            std::wstring line;
            for (std::size_t index = 0; index < MassLineGlyphs; ++index)
                line.push_back(static_cast<wchar_t>(L'A' + index % 26));
            layout_ = services.textRendering->CreateLayout(line, Command(font_, 8.0F));
        }
        void Render(const RenderContext &context, const double seconds) override
        {
            if (seconds >= nextStep_)
                Step(seconds);
            auto command = Command(font_, 8.0F);
            command.style.color = {1.0F, 1.0F, 1.0F, 0.2F};
            const std::size_t rows = (std::max)(1U, (context.height - ReferenceHeight) / 10);
            for (std::size_t line = 0; line < glyphs_ / MassLineGlyphs; ++line)
            {
                command.positionPixels = {0.0F, static_cast<float>(ReferenceHeight + (line % rows) * 10)};
                // Every glyph reaches the GPU: the clip only keeps them off the reference text.
                context.textRendering->Submit(layout_, command);
            }
        }
        [[nodiscard]] std::string State() const override { return std::to_string(glyphs_) + " glyphs"; }

      private:
        void Step(const double seconds)
        {
            nextStep_ = seconds + MassStepSeconds;
            if (glyphs_ >= peak_)
            {
                // Two steps without text: what stays allocated afterwards shows.
                glyphs_ = 0;
                nextStep_ = seconds + 2 * MassStepSeconds;
                return;
            }
            glyphs_ = glyphs_ == 0 ? MassFirstGlyphs : (std::min)(peak_, glyphs_ * 2);
        }

        std::size_t peak_;
        FontHandle font_;
        TextLayoutHandle layout_;
        std::size_t glyphs_{};
        double nextStep_{};
    };

    std::wstring LabelText(Numbers &numbers)
    {
        std::wstring text;
        const std::uint32_t length = 1 + numbers.Next(12);
        for (std::uint32_t index = 0; index < length; ++index)
            text.push_back(numbers.Next(2) == 0 ? static_cast<wchar_t>(L'A' + numbers.Next(26))
                                                : static_cast<wchar_t>(FirstSyllable + numbers.Next(SyllableCount)));
        return text;
    }

    // A canvas of labels, as screens are built. `AddLabels` fills it.
    class LabelLoad : public ITextLoad
    {
      public:
        LabelLoad(const std::uint32_t width, const std::uint32_t height)
            : width_(static_cast<float>(width)), height_(static_cast<float>(height)), canvas_({width_, height_})
        {
        }
        void Render(const RenderContext &context, double) override
        {
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas_, context, {}, 0);
        }

      protected:
        void AddLabels(const float smallest, const float largest)
        {
            constexpr std::size_t columns = 8;
            for (std::size_t index = 0; index < LabelCount; ++index)
            {
                const float cellWidth = width_ / columns;
                const float rows = static_cast<float>(LabelCount / columns);
                const float cellHeight = (height_ - 2.0F * ReferenceHeight) / rows;
                // Canvas y points up; the top ReferenceHeight pixels belong to the reference text.
                const Rect place{-width_ / 2 + static_cast<float>(index % columns) * cellWidth,
                                 -height_ / 2 + static_cast<float>(index / columns) * cellHeight, cellWidth, cellHeight};
                auto &node = CreateLabel(canvas_.Root(), place, LabelText(numbers_));
                auto &label = *node.GetComponent<TextVisualComponent>();
                label.SetFont({TextFontSource::System, L"Segoe UI"});
                label.SetFontSize(smallest + static_cast<float>(numbers_.Next(static_cast<std::uint32_t>(largest - smallest) + 1)));
                label.SetFontWeight(static_cast<std::uint16_t>(100 * (1 + numbers_.Next(9))));
                nodes_.push_back(node.Id());
            }
        }
        void RemoveLabels()
        {
            for (const auto node : nodes_)
                static_cast<void>(canvas_.Root().RemoveChild(node));
            nodes_.clear();
        }
        [[nodiscard]] Visual2DCanvas &Canvas() { return canvas_; }

      private:
        float width_, height_;
        Visual2DCanvas canvas_;
        Numbers numbers_;
        std::vector<NodeId> nodes_;
    };

    // Shows and hides every label in turn, one frame each.
    class BlinkLoad final : public LabelLoad
    {
      public:
        using LabelLoad::LabelLoad;
        void Initialize(const EngineServices &, FontHandle) override { AddLabels(10.0F, 40.0F); }
        void Render(const RenderContext &context, const double seconds) override
        {
            visible_ = !visible_;
            changes_ += 1;
            Canvas().Root().SetVisible(visible_);
            LabelLoad::Render(context, seconds);
        }
        [[nodiscard]] std::string State() const override { return std::to_string(changes_) + " shows and hides"; }

      private:
        bool visible_{};
        std::uint64_t changes_{};
    };

    // Throws every label away and makes new ones with other text, sizes and weights, every frame.
    class ChurnLoad final : public LabelLoad
    {
      public:
        using LabelLoad::LabelLoad;
        void Render(const RenderContext &context, const double seconds) override
        {
            RemoveLabels();
            AddLabels(8.0F, 90.0F);
            ++replacements_;
            LabelLoad::Render(context, seconds);
        }
        [[nodiscard]] std::string State() const override { return std::to_string(replacements_) + " label sets"; }

      private:
        std::uint64_t replacements_{};
    };

    std::unique_ptr<ITextLoad> MakeLoad(const TextStressOptions &options)
    {
        if (options.kind == "text-pages")
            return std::make_unique<PagesLoad>(options.peak);
        if (options.kind == "text-mass")
            return std::make_unique<MassLoad>(options.peak);
        if (options.kind == "text-blink")
            return std::make_unique<BlinkLoad>(options.width, options.height);
        return std::make_unique<ChurnLoad>(options.width, options.height);
    }

    class TextStressClient final : public IGameClient
    {
      public:
        TextStressClient(const TextStressOptions &options, TextStressResult &result, IEngineDiagnosticSink &sink,
                         std::function<void(std::string_view)> log)
            : options_(options), result_(result), sink_(sink), log_(std::move(log)), load_(MakeLoad(options))
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.windowTitle = L"PhantomCore text stress";
            config.showWindow = !options_.hidden;
            config.windowWidth = options_.width;
            config.windowHeight = options_.height;
            config.windowMode = WindowMode::Borderless;
            config.renderRateMode = options_.rate;
            config.backgroundRenderRateHz = std::nullopt;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.clearColor = {0.0F, 0.0F, 0.0F, 1.0F};
            config.diagnostics.sink = &sink_;
            config.diagnostics.graphicsDeviceRemovedData = true;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            font_ = std::get<FontHandle>(services.textRendering->TryLoadSystemFont(L"Segoe UI"));
            load_->Initialize(services, font_);
        }
        bool Update(const UpdateContext &context) override
        {
            result_.seconds = context.totalSeconds;
            if (context.performance && context.performance->measurementIndex != measurement_)
                Log(context.totalSeconds, *context.performance);
            CompareReference();
            return context.totalSeconds < options_.seconds;
        }
        void Render(const RenderContext &context) override
        {
            ++result_.frames;
            load_->Render(context, result_.seconds);
            if (result_.seconds < nextReference_ || reference_.valid())
                return;
            nextReference_ = result_.seconds + ReferenceSeconds;
            DrawReference(context);
            reference_ = context.ReadImage();
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

      private:
        void Log(const double seconds, const PerformanceStatistics &now)
        {
            measurement_ = now.measurementIndex;
            const auto use = ReadProcessUse();
            log_("  " + std::to_string(static_cast<int>(seconds)) + "s fps " + std::to_string(now.framesPerSecond) + " longest " +
                 std::to_string(static_cast<int>(now.longestLoopSeconds * 1000)) + "ms pages " + std::to_string(now.textAtlasPages) +
                 " raster " + std::to_string(now.textGlyphRasterizations) + " evict " + std::to_string(now.textAtlasEvictions) +
                 " blocks " + std::to_string(now.textureDescriptorBlocks) + " draws " + std::to_string(now.peakDrawCallsPerFrame) +
                 " vram " + std::to_string(now.graphicsMemoryUsageBytes / (1024 * 1024)) + "MB private " +
                 std::to_string(use.privateMegabytes) + "MB handles " + std::to_string(use.handles) + " | " + load_->State());
        }
        // Text nothing else draws: between two references its glyphs may lose their atlas place and come back.
        void DrawReference(const RenderContext &context) const
        {
            auto command = Command(font_, 28.0F);
            command.clipRectPixels = {0.0F, 0.0F, static_cast<float>(ReferenceWidth), static_cast<float>(ReferenceHeight)};
            command.positionPixels = {4.0F, 4.0F};
            context.textRendering->Submit(L"Reference 기준 글자 가나다 0123 Wgj", command);
            command.style.fontWeight = 700;
            command.style.fontSizePixels = 21.0F;
            command.positionPixels = {4.0F, 44.0F};
            context.textRendering->Submit(L"또 다른 기준 AaBb 힣 ?!", command);
        }
        void CompareReference()
        {
            if (!reference_.valid() || reference_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return;
            const RgbaImage &image = reference_.get();
            std::vector<std::uint8_t> pixels;
            for (std::uint32_t y = 0; y < (std::min)(ReferenceHeight, image.height); ++y)
            {
                const auto row = image.pixels.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * image.width * 4);
                pixels.insert(pixels.end(), row, row + static_cast<std::ptrdiff_t>((std::min)(ReferenceWidth, image.width)) * 4);
            }
            reference_ = {};
            const bool drawn = std::ranges::any_of(pixels, [](const std::uint8_t value) { return value > 128 && value < 255; });
            if (first_.empty())
            {
                first_ = std::move(pixels);
                log_(drawn ? "  reference text captured" : "  REFERENCE TEXT IS MISSING");
                return;
            }
            ++result_.compared;
            if (pixels == first_)
                return;
            ++result_.different;
            log_("  REFERENCE DIFFERS at " + std::to_string(result_.seconds) + "s");
        }

        const TextStressOptions &options_;
        TextStressResult &result_;
        IEngineDiagnosticSink &sink_;
        std::function<void(std::string_view)> log_;
        std::unique_ptr<ITextLoad> load_;
        FontHandle font_;
        std::shared_future<RgbaImage> reference_;
        std::vector<std::uint8_t> first_;
        double nextReference_{};
        std::uint64_t measurement_{};
    };
} // namespace

bool IsTextStress(const std::string_view kind)
{
    return kind == "text-pages" || kind == "text-mass" || kind == "text-blink" || kind == "text-churn";
}

std::unique_ptr<IGameClient> CreateTextStress(const TextStressOptions &options, TextStressResult &result,
                                              IEngineDiagnosticSink &sink, std::function<void(std::string_view)> log)
{
    return std::make_unique<TextStressClient>(options, result, sink, std::move(log));
}

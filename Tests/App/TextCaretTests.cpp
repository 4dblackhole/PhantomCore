#include "TextCaretTests.h"
#include "PhantomCore.h"

#include <cmath>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace PhantomCore;

namespace
{
    // Pixels the last stop may differ from the measured width (rounding inside DirectWrite).
    constexpr float WidthTolerance = 0.5F;

    void Require(const bool condition, const std::string& message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    [[nodiscard]] bool HasStop(const std::span<const TextCaretStop> stops, const std::uint32_t index)
    {
        for (const TextCaretStop& stop : stops)
        {
            if (stop.index == index)
                return true;
        }
        return false;
    }

    // Lays the texts out with DirectWrite through the engine and checks their caret stops; no frame is drawn.
    class CaretClient final : public IGameClient
    {
    public:
        explicit CaretClient(bool& completed) : completed_(completed) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices& services) override
        {
            TextRenderSystem& text = *services.textRendering;
            TextDrawCommand command;
            command.style.font = std::get<FontHandle>(text.TryLoadSystemFont(L"Segoe UI"));
            command.style.fontSizePixels = 24.0F;
            command.layoutSizePixels = {2000.0F, 40.0F};
            Require(text.CreateLayout(L"plain", command)->CaretStopsPixels().empty(),
                    "A layout made without measureCaretStops has no stops");
            command.measureCaretStops = true;
            for (const std::wstring_view sample :
                 {std::wstring_view{L"Hello, world"}, std::wstring_view{L"한글 입력"}, std::wstring_view{L"かなカナ漢字"},
                  std::wstring_view{L"a\U0001F600b"}, std::wstring_view{L"éx"}, std::wstring_view{L""}})
                Check(text, command, sample);
            const TextLayoutHandle pair = text.CreateLayout(L"a\U0001F600b", command);
            Require(HasStop(pair->CaretStopsPixels(), 1) && !HasStop(pair->CaretStopsPixels(), 2),
                    "A surrogate pair is one cluster");
            const TextLayoutHandle combined = text.CreateLayout(L"éx", command);
            Require(!HasStop(combined->CaretStopsPixels(), 1), "A combining mark joins its base");
            completed_ = true;
        }
        bool Update(const UpdateContext&) override
        {
            return false;
        }
        void Render(const RenderContext&) override {}
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        static void Check(TextRenderSystem& text, const TextDrawCommand& command, const std::wstring_view sample)
        {
            const TextLayoutHandle layout = text.CreateLayout(sample, command);
            const std::span<const TextCaretStop> stops = layout->CaretStopsPixels();
            const std::string name = "Text of " + std::to_string(sample.size()) + " units";
            Require(!stops.empty() && stops.front().index == 0 && stops.back().index == sample.size(),
                    name + ": stops run from 0 to the end");
            for (std::size_t at = 1; at < stops.size(); ++at)
            {
                Require(stops[at].index > stops[at - 1].index && stops[at].x >= stops[at - 1].x,
                        name + ": stops rise left to right");
            }
            Require(std::abs(stops.back().x - stops.front().x - layout->SizePixels().x) <= WidthTolerance,
                    name + ": the last stop ends at the measured width");
            std::cout << "Text caret: " << name << ", " << stops.size() << " stops, width " << stops.back().x << '\n';
        }

        bool& completed_;
    };
}

int TestTextCaretStops()
{
    bool completed = false;
    try
    {
        const int result = Run(std::make_unique<CaretClient>(completed));
        return result == EXIT_SUCCESS && completed ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}

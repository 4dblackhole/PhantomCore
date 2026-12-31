#include "TextPixelTests.h"
#include "PhantomCore.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <future>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

using namespace PhantomCore;

namespace
{
    constexpr std::uint32_t Width = 300, Height = 120;
    struct PixelFixture
    {
        FontHandle font;
        std::shared_future<RgbaImage> capture;

        bool VerifyPixels()
        {
            const auto& image = capture.get();
            if (image.width < Width || image.height < Height ||
                image.pixels.size() != static_cast<std::size_t>(image.width) * image.height * 4)
                throw std::runtime_error("Text pixel fixture received an invalid frame image.");
            const auto channel = [&](std::uint32_t x, std::uint32_t y, std::uint32_t color)
            {
                return image.pixels[(static_cast<std::size_t>(y) * image.width + x) * 4 + color] / 255.0;
            };
            constexpr double background = 15.0 / 255;
            double error = 0;
            std::size_t covered = 0;
            for (std::uint32_t y = 0; y < 80; ++y)
                for (std::uint32_t x = 0; x < 80; ++x)
                {
                    const double a =
                        std::clamp((channel(110 + x, 10 + y, 0) - background) / (1 - background), 0.0, 1.0);
                    const double b =
                        std::clamp((channel(210 + x, 10 + y, 0) - background) / (1 - background), 0.0, 1.0);
                    if (a > .5 && b > .5)
                        ++covered;
                    const double behind = background * (1 - a) * (1 - b);
                    const std::array<double, 3> expected{b * (1 - a) + behind, behind, a + behind};
                    for (std::uint32_t color = 0; color < 3; ++color)
                        error += std::abs(channel(10 + x, 10 + y, color) - expected[color]) * 255;
                }
            error /= 80 * 80 * 3;
            std::cout << "Text alpha paint order: byte error=" << error << ", overlapping pixels=" << covered << '\n';
            return error < 1 && covered > 100;
        }
    };
    class PixelClient final : public IGameClient
    {
      public:
        explicit PixelClient(PixelFixture &fixture) : fixture_(fixture)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = Width;
            config.windowHeight = Height;
            config.clearColor = {.06F, .06F, .06F, 1};
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            fixture_.font = std::get<FontHandle>(services.textRendering->TryLoadSystemFont(L"Segoe UI"));
        }
        bool Update(const UpdateContext &) override
        {
            return !rendered_;
        }
        void Render(const RenderContext &context) override
        {
            auto& text = *context.textRendering;
            TextDrawCommand draw;
            draw.style.font = fixture_.font;
            draw.style.fontSizePixels = 64;
            draw.layoutSizePixels = {80, 80};
            draw.positionPixels = {0, 1000};
            text.Submit(L"A", draw); // A occupies an early atlas page.
            std::wstring bank;
            for (std::uint32_t index = 0; index < 1000; ++index)
                bank.push_back(static_cast<wchar_t>(0xAC00U + index));
            text.Submit(bank, draw);
            draw.positionPixels = {10, 10};
            draw.style.color = {1, 0, 0, 1};
            text.Submit(L"B", draw); // B occupies a later page, but paints first.
            draw.style.color = {0, 0, 1, 1};
            text.Submit(L"A", draw);
            draw.style.color = {1, 1, 1, 1};
            draw.positionPixels = {110, 10};
            text.Submit(L"A", draw);
            draw.positionPixels = {210, 10};
            text.Submit(L"B", draw);
            fixture_.capture = context.ReadImage();
            rendered_ = true;
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void Shutdown() noexcept override
        {
        }

      private:
        PixelFixture &fixture_;
        bool rendered_{};
    };
    // The height of the window decides every size; its width only moves what is aligned to a side or the middle. The
    // same Canvas is drawn at two widths of one height, 1920x1080 and 2100x1080 at half size, and the pixels compared.
    constexpr std::uint32_t AspectHeight = 540, NarrowWidth = 960, WideWidth = 1050;
    constexpr std::uint32_t ItemWidth = 200; // Pixels each anchored item is compared over.
    struct AspectFixture
    {
        std::shared_future<RgbaImage> narrow, wide;
        std::optional<Size> narrowText, wideText;

        // Whether the columns from narrowX of the narrow picture are those from wideX of the wide one.
        [[nodiscard]] bool SameColumns(const std::uint32_t narrowX, const std::uint32_t wideX) const
        {
            const auto &first = narrow.get();
            const auto &second = wide.get();
            for (const auto *const image : {&first, &second})
                if (image->width < WideWidth || image->height < AspectHeight)
                    throw std::runtime_error("The frame image is " + std::to_string(image->width) + "x" + std::to_string(image->height));
            std::size_t drawn = 0;
            for (std::uint32_t y = 0; y < AspectHeight; ++y)
                for (std::uint32_t x = 0; x < ItemWidth; ++x)
                {
                    const auto *const from = &first.pixels[(static_cast<std::size_t>(y) * first.width + narrowX + x) * 4];
                    const auto *const to = &second.pixels[(static_cast<std::size_t>(y) * second.width + wideX + x) * 4];
                    if (!std::equal(from, from + 3, to))
                        return false;
                    if (from[0] > 128)
                        ++drawn;
                }
            return drawn > 100;
        }
        [[nodiscard]] bool Verify() const
        {
            const bool left = SameColumns(0, 0);
            const bool middle = SameColumns((NarrowWidth - ItemWidth) / 2, (WideWidth - ItemWidth) / 2);
            const bool right = SameColumns(NarrowWidth - ItemWidth, WideWidth - ItemWidth);
            const bool text = narrowText && wideText && narrowText->width == wideText->width &&
                              narrowText->height == wideText->height;
            std::cout << "Window width: left same=" << left << ", middle same=" << middle << ", right same=" << right
                      << ", text size same=" << text << std::endl;
            return left && middle && right && text;
        }
    };
    class AspectClient final : public IGameClient
    {
      public:
        explicit AspectClient(AspectFixture &fixture) : fixture_(fixture) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = WideWidth;
            config.windowHeight = AspectHeight;
            config.clearColor = {.06F, .06F, .06F, 1};
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            visuals_ = services.visual2DRendering.Get();
            // Logical bounds: 100 units are 75 pixels in this window.
            label_ = &AddItem(Anchor::TopLeft, {10, -60, 240, 50}, TextAlignment::Leading);
            static_cast<void>(AddItem(Anchor::Center, {-120, -25, 240, 50}, TextAlignment::Center));
            static_cast<void>(AddItem(Anchor::BottomRight, {-250, 10, 240, 50}, TextAlignment::Trailing));
        }
        bool Update(const UpdateContext &) override
        {
            const auto measured = label_->GetComponent<TextVisualComponent>()->MeasuredSize();
            if (frames_ == 1)
                fixture_.narrowText = measured;
            if (frames_ == 2)
                fixture_.wideText = measured;
            return frames_ < 2;
        }
        void Render(const RenderContext &context) override
        {
            const bool wide = frames_ == 1;
            canvas_.SetViewportSize({static_cast<float>(wide ? WideWidth : NarrowWidth), static_cast<float>(AspectHeight)});
            visuals_->SubmitScreen(canvas_, context);
            (wide ? fixture_.wide : fixture_.narrow) = context.ReadImage();
            ++frames_;
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

      private:
        Visual2DNode &AddItem(const Anchor anchor, const Rect bounds, const TextAlignment alignment)
        {
            auto &label = CreateLabel(canvas_.AnchorNode(anchor), bounds, L"Width \uB3D9\uCEBF 123", "Item");
            auto &text = *label.GetComponent<TextVisualComponent>();
            text.SetFontSize(22);
            text.SetTextColor({1, 1, 1, 1});
            text.SetHorizontalAlignment(alignment);
            return label;
        }
        AspectFixture &fixture_;
        Visual2DRenderSystem *visuals_{}; // The engine's, alive until Shutdown.
        Visual2DCanvas canvas_{{1280, 720}};
        Visual2DNode *label_{}; // canvas_'s.
        int frames_{};
    };
} // namespace

int TestTextPixelOrder()
{
    PixelFixture fixture;
    if (Run(std::make_unique<PixelClient>(fixture)) != 0)
        return 1;
    return fixture.VerifyPixels() ? 0 : 1;
}

int TestWindowWidthPixels()
{
    AspectFixture fixture;
    if (Run(std::make_unique<AspectClient>(fixture)) != 0)
        return 1;
    return fixture.Verify() ? 0 : 1;
}

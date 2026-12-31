#include "PixelImageTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr std::uint32_t Extent = 128;
    constexpr unsigned Frames = 13;

    std::vector<std::uint8_t> Pixels(std::initializer_list<std::array<std::uint8_t, 3>> colors)
    {
        std::vector<std::uint8_t> pixels;
        for (const auto &color : colors)
            pixels.insert(pixels.end(), {color[0], color[1], color[2], 255});
        return pixels;
    }

    // Draws a pixel image over the whole Canvas and walks it through creation, capacity, release and slot reuse.
    class PixelImageClient final : public IGameClient
    {
    public:
        PixelImageClient(std::vector<std::string> &failures, std::shared_future<RgbaImage> &first,
                         std::shared_future<RgbaImage> &reused)
            : failures_(failures), first_(first), reused_(reused) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = Extent;
            config.windowHeight = Extent;
            config.autoExitAfterRenderedFrames = Frames;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.clearColor = {0, 0, 0, 1};
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            rendering_ = services.visual2DRendering.Get();
            // A size the pixels do not fit is a reason, as a full set of slots is; nothing is made.
            const auto short_ = Pixels({{255, 0, 0}});
            const bool emptyRefused = std::holds_alternative<std::string>(rendering_->CreatePixelImage(0, 1, {}));
            const bool shortRefused = std::holds_alternative<std::string>(rendering_->CreatePixelImage(2, 1, short_));
            if (!emptyRefused || !shortRefused)
                failures_.push_back("an empty size and a wrong byte count must be reasons");
            // A side past the largest texture (16384) is a reason too, in either direction.
            constexpr std::uint32_t TooLong = 16385;
            const std::vector<std::uint8_t> strip(std::size_t{TooLong} * 4, 255);
            const bool wideRefused = std::holds_alternative<std::string>(rendering_->CreatePixelImage(TooLong, 1, strip));
            const bool tallRefused = std::holds_alternative<std::string>(rendering_->CreatePixelImage(1, TooLong, strip));
            if (!wideRefused || !tallRefused)
                failures_.push_back("a side longer than the largest texture must be a reason");
            // Left half red, right half blue.
            const auto twoColors = Pixels({{255, 0, 0}, {0, 0, 255}});
            firstImage_ = std::get<ImageHandle>(rendering_->CreatePixelImage(2, 1, twoColors));
            if (rendering_->GetImageSize(firstImage_).value_or(Size{}).width != 2)
                failures_.push_back("A pixel image must report its pixel size.");
            sprite_ = &CreateSprite(canvas_.Root(), {-64, -64, 128, 128}, firstImage_);
            sprite_->GetComponent<SpriteVisualComponent>()->SetTint({1, 1, 1, 1});
        }
        bool Update(const UpdateContext &) override { return true; }
        void Render(const RenderContext &context) override
        {
            ++frame_;
            const auto green = Pixels({{0, 255, 0}});
            if (frame_ == 2)
            {
                // Fill every slot, then release one: it is not free in the frame being recorded, which may sample it.
                while (images_.size() + 1 < MaxPixelImages)
                    images_.push_back(std::get<ImageHandle>(rendering_->CreatePixelImage(1, 1, green)));
                ExpectNoRoom(green, "capacity");
                rendering_->ReleaseImage(images_.back());
                images_.pop_back();
                ExpectNoRoom(green, "retired slot reuse");
            }
            if (frame_ == 6)
            {
                Expect([&] { images_.push_back(std::get<ImageHandle>(rendering_->CreatePixelImage(1, 1, green))); }, false, "slot after its frame");
                // The sprite keeps naming the released image and draws nothing until it gets the next one.
                rendering_->ReleaseImage(firstImage_);
                rendering_->ReleaseImage(firstImage_);
            }
            if (frame_ == 10)
            {
                const auto yellow = Pixels({{255, 255, 0}});
                const auto reused = std::get<ImageHandle>(rendering_->CreatePixelImage(1, 1, yellow));
                sprite_->GetComponent<SpriteVisualComponent>()->SetImage(reused);
            }
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas_, context, {}, 0);
            if (frame_ == 1)
                first_ = context.ReadImage();
            if (frame_ == 12)
                reused_ = context.ReadImage();
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        // No room is expected and is a reason, not an exception, and nothing is made.
        void ExpectNoRoom(const std::vector<std::uint8_t> &pixels, const char *name)
        {
            const ThrownExceptionWatch watch;
            const auto made = rendering_->CreatePixelImage(1, 1, pixels);
            const auto *const reason = std::get_if<std::string>(&made);
            const bool said = reason != nullptr && !reason->empty();
            if (!said || watch.Count() != 0)
                failures_.push_back(std::string(name) + ": a full set of slots must be a reason and no exception");
        }
        template <class Action> void Expect(Action action, bool throws, const char *name)
        {
            bool threw = false;
            try
            {
                action();
            }
            catch (const std::exception &)
            {
                threw = true;
            }
            if (threw != throws)
                failures_.push_back(std::string(name) + (throws ? ": expected a rejection" : ": unexpected rejection"));
        }
        std::vector<std::string> &failures_;
        std::shared_future<RgbaImage> &first_;
        std::shared_future<RgbaImage> &reused_;
        Visual2DRenderSystem *rendering_{};
        Visual2DCanvas canvas_{{Extent, Extent}};
        Visual2DNode *sprite_{};
        ImageHandle firstImage_;
        std::vector<ImageHandle> images_;
        unsigned frame_{};
    };

    // Replaces a grid of images on every frame, so each frame draws images whose uploads went out just before it while
    // the GPU still reads the buffers of earlier frames. Every image has its own colour over its opposite: an upload
    // that read another image's rows, or came after the draw, shows in the capture.
    class ImageGridClient final : public IGameClient
    {
    public:
        static constexpr std::uint32_t Columns = 3, Cells = Columns * Columns;
        static constexpr unsigned Rounds = 16;
        // The rounds captured: the first, the one whose images are the largest, the one after it, and the last.
        static constexpr unsigned LargeRound = 5;
        static constexpr std::array CapturedRounds{0U, LargeRound, LargeRound + 1, Rounds - 1};
        using Captures = std::array<std::shared_future<RgbaImage>, CapturedRounds.size()>;

        explicit ImageGridClient(Captures &captures) : captures_(captures) {}
        [[nodiscard]] static std::array<std::uint8_t, 3> TopColor(const unsigned round, const std::uint32_t cell)
        {
            constexpr unsigned Shades = 5, ShadeStep = 60;
            const unsigned number = round * Cells + cell;
            return {static_cast<std::uint8_t>(number % Shades * ShadeStep),
                    static_cast<std::uint8_t>(number / Shades % Shades * ShadeStep),
                    static_cast<std::uint8_t>(number / (Shades * Shades) % Shades * ShadeStep)};
        }
        [[nodiscard]] static std::array<std::uint8_t, 3> Opposite(const std::array<std::uint8_t, 3> &color)
        {
            constexpr int Most = 255;
            return {static_cast<std::uint8_t>(Most - color[0]), static_cast<std::uint8_t>(Most - color[1]),
                    static_cast<std::uint8_t>(Most - color[2])};
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = Extent;
            config.windowHeight = Extent;
            config.autoExitAfterRenderedFrames = Rounds;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.clearColor = {0, 0, 0, 1};
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            rendering_ = services.visual2DRendering.Get();
            constexpr float Half = static_cast<float>(Extent) / 2, Side = static_cast<float>(Extent) / Columns;
            for (std::uint32_t cell = 0; cell < Cells; ++cell)
            {
                const float left = static_cast<float>(cell % Columns) * Side - Half;
                // The first row of cells is the top of the screen; a Canvas's Y points up.
                const float bottom = Half - static_cast<float>(cell / Columns + 1) * Side;
                auto &sprite = CreateSprite(canvas_.Root(), {left, bottom, Side, Side});
                sprite.GetComponent<SpriteVisualComponent>()->SetTint({1, 1, 1, 1});
                sprites_[cell] = &sprite;
            }
        }
        // The images are made here, outside a frame, as a game's screens make theirs.
        bool Update(const UpdateContext &) override
        {
            if (made_ != drawn_)
                return true;
            for (std::uint32_t cell = 0; cell < Cells; ++cell)
            {
                const auto image = std::get<ImageHandle>(MakeImage(made_, cell));
                sprites_[cell]->GetComponent<SpriteVisualComponent>()->SetImage(image);
                rendering_->ReleaseImage(std::exchange(images_[cell], image));
            }
            ++made_;
            return true;
        }
        void Render(const RenderContext &context) override
        {
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas_, context, {}, 0);
            for (std::size_t capture = 0; capture < CapturedRounds.size(); ++capture)
                if (CapturedRounds[capture] == drawn_)
                    captures_[capture] = context.ReadImage();
            ++drawn_;
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        // Eight small images need several shared buffers and the ninth is larger than one. The large round's images
        // together pass the size at which a batch is submitted without waiting for its frame.
        [[nodiscard]] std::variant<ImageHandle, std::string> MakeImage(const unsigned round, const std::uint32_t cell)
        {
            const bool large = round == LargeRound || cell + 1 == Cells;
            const std::uint32_t width = large ? 2048 : 512, height = large ? 1024 : 510;
            const auto top = TopColor(round, cell), bottom = Opposite(top);
            const std::size_t half = static_cast<std::size_t>(width) * height / 2;
            std::vector<std::array<std::uint8_t, 4>> pixels(half, {top[0], top[1], top[2], 255});
            pixels.resize(half * 2, {bottom[0], bottom[1], bottom[2], 255});
            return rendering_->CreatePixelImage(width, height, {pixels.front().data(), pixels.size() * 4});
        }
        Captures &captures_;
        Visual2DRenderSystem *rendering_{};
        Visual2DCanvas canvas_{{Extent, Extent}};
        std::array<Visual2DNode *, Cells> sprites_{};
        std::array<ImageHandle, Cells> images_{};
        unsigned made_{}, drawn_{};
    };

    // Draws one 8x1 image over the whole Canvas three ways: in two colours with levels and a solid shape, in two
    // colours over the whole range under a tint, and as the image itself. Its pixels are opaque black, opaque white,
    // opaque middle grey and half-transparent black, two of each, so the screen between a pair shows that colour
    // unmixed with its neighbours.
    class DuotoneClient final : public IGameClient
    {
    public:
        static constexpr Color Yellow{1, 1, 0, 1}, Blue{0, 0, 1, 1};
        // Dark and light from a quarter to three quarters of the range; half the image's alpha is already solid.
        static constexpr ImageDuotone Levelled{Yellow, Blue, 0.25F, 0.75F, 0.5F};
        static constexpr ImageDuotone Whole{Yellow, Blue};
        static constexpr Color Tint{1, 0.5F, 1, 1};

        explicit DuotoneClient(std::array<std::shared_future<RgbaImage>, 3> &captures) : captures_(captures) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = Extent;
            config.windowHeight = Extent;
            config.autoExitAfterRenderedFrames = 6;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.clearColor = {0, 0, 0, 1};
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            constexpr std::array<std::array<std::uint8_t, 4>, 4> Colours{
                {{0, 0, 0, 255}, {255, 255, 255, 255}, {128, 128, 128, 255}, {0, 0, 0, 128}}};
            std::vector<std::uint8_t> pixels;
            for (const auto &colour : Colours)
                for (int copy = 0; copy < 2; ++copy)
                    pixels.insert(pixels.end(), colour.begin(), colour.end());
            const auto image = std::get<ImageHandle>(
                services.visual2DRendering->CreatePixelImage(static_cast<std::uint32_t>(Colours.size() * 2), 1, pixels));
            sprite_ = CreateSprite(canvas_.Root(), {-64, -64, 128, 128}, image).GetComponent<SpriteVisualComponent>();
            sprite_->SetTint({1, 1, 1, 1});
            sprite_->SetDuotone(Levelled);
        }
        bool Update(const UpdateContext &) override { return true; }
        void Render(const RenderContext &context) override
        {
            ++frame_;
            if (frame_ == 3)
            {
                sprite_->SetDuotone(Whole);
                sprite_->SetTint(Tint);
            }
            if (frame_ == 5)
            {
                sprite_->SetDuotone(std::nullopt);
                sprite_->SetTint({1, 1, 1, 1});
            }
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas_, context, {}, 0);
            if (frame_ % 2 == 1 && frame_ / 2 < captures_.size())
                captures_[frame_ / 2] = context.ReadImage();
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        std::array<std::shared_future<RgbaImage>, 3> &captures_;
        Visual2DCanvas canvas_{{Extent, Extent}};
        SpriteVisualComponent *sprite_{};
        unsigned frame_{};
    };

    std::array<int, 3> Sample(const RgbaImage &image, std::uint32_t x, std::uint32_t y)
    {
        const std::size_t pixel = (static_cast<std::size_t>(y) * image.width + x) * 4;
        return {image.pixels.at(pixel), image.pixels.at(pixel + 1), image.pixels.at(pixel + 2)};
    }

    // Runs a client on a thread of its own and adds what went wrong, GPU messages included.
    void RunClient(std::unique_ptr<IGameClient> client, std::vector<std::string> &failures)
    {
        std::packaged_task<int()> run([&] {
            GraphicsDiagnostics diagnostics;
            const int result = RunWithGraphicsDiagnostics(std::move(client), diagnostics);
            for (const auto &message : diagnostics.messages)
                failures.push_back("GPU: " + message.description);
            return result != 0 || diagnostics.status == GraphicsDiagnostics::Status::ReadFailed ? 1 : 0;
        });
        auto exitCode = run.get_future();
        std::jthread(std::move(run)).join();
        if (exitCode.get() != 0)
            failures.push_back("The engine run failed.");
    }

    void CheckImageGrid(std::vector<std::string> &failures)
    {
        using Grid = ImageGridClient;
        Grid::Captures captures;
        RunClient(std::make_unique<Grid>(captures), failures);
        constexpr std::uint32_t Side = Extent / Grid::Columns;
        for (std::size_t capture = 0; capture < captures.size(); ++capture)
        {
            const unsigned round = Grid::CapturedRounds[capture];
            if (!captures[capture].valid())
            {
                failures.push_back("image grid: no capture of round " + std::to_string(round));
                continue;
            }
            const RgbaImage &image = captures[capture].get();
            for (std::uint32_t cell = 0; cell < Grid::Cells; ++cell)
            {
                const std::uint32_t x = cell % Grid::Columns * Side + Side / 2, y = cell / Grid::Columns * Side;
                const auto top = Grid::TopColor(round, cell), bottom = Grid::Opposite(top);
                const auto differs = [](const std::array<int, 3> &shown, const std::array<std::uint8_t, 3> &expected)
                {
                    constexpr int Tolerance = 3;
                    return !std::ranges::equal(shown, expected,
                                               [](const int a, const int b) { return std::abs(a - b) <= Tolerance; });
                };
                const auto check = [&](const std::array<int, 3> &shown, const std::array<std::uint8_t, 3> &expected,
                                       const char *const half)
                {
                    if (differs(shown, expected))
                        failures.push_back(std::format("image grid: round {}, cell {}, {} half: {},{},{} instead of "
                                                       "{},{},{}", round, cell, half, shown[0], shown[1], shown[2],
                                                       expected[0], expected[1], expected[2]));
                };
                check(Sample(image, x, y + Side / 4), top, "top");
                check(Sample(image, x, y + Side * 3 / 4), bottom, "bottom");
            }
        }
    }
    // A duotone draws the image's dark and light in its two colours inside the image's alpha; without one the image
    // draws its own colours as before.
    void CheckDuotone(std::vector<std::string> &failures)
    {
        std::array<std::shared_future<RgbaImage>, 3> captures;
        RunClient(std::make_unique<DuotoneClient>(captures), failures);
        if (!std::ranges::all_of(captures, [](const auto &capture) { return capture.valid(); }))
        {
            failures.push_back("duotone: no captures");
            return;
        }
        // The middle of each pair of equal pixels across the Canvas.
        constexpr std::array<std::uint32_t, 4> Columns{16, 48, 80, 112};
        const auto near = [](const std::array<int, 3> &shown, const std::array<int, 3> &expected) {
            return std::ranges::equal(shown, expected, [](const int a, const int b) { return std::abs(a - b) <= 3; });
        };
        const auto expect = [&](const std::size_t capture, const std::size_t column, const std::array<int, 3> &expected,
                                const char *const name) {
            const auto shown = Sample(captures[capture].get(), Columns[column], Extent / 2);
            if (!near(shown, expected))
                failures.push_back(std::format("duotone: {}: {},{},{} instead of {},{},{}", name, shown[0], shown[1],
                                               shown[2], expected[0], expected[1], expected[2]));
        };
        expect(0, 0, {255, 255, 0}, "black is the dark colour");
        expect(0, 1, {0, 0, 255}, "white is the light colour");
        expect(0, 2, {127, 127, 128}, "grey halfway between the levels is the two colours in equal parts");
        expect(0, 3, {255, 255, 0}, "alpha at the opaque alpha draws a solid shape");
        expect(1, 0, {255, 128, 0}, "the tint multiplies the dark colour");
        expect(1, 1, {0, 0, 255}, "the tint multiplies the light colour");
        expect(1, 2, {127, 64, 128}, "grey mixes over the whole range under the tint");
        expect(1, 3, {128, 64, 0}, "the image's alpha is kept unless an opaque alpha is given");
        expect(2, 0, {0, 0, 0}, "without it black is black");
        expect(2, 1, {255, 255, 255}, "without it white is white");
        expect(2, 2, {128, 128, 128}, "without it grey is grey");
    }
} // namespace

int TestPixelImages()
{
    try
    {
        std::vector<std::string> failures;
        std::shared_future<RgbaImage> first, reused;
        RunClient(std::make_unique<PixelImageClient>(failures, first, reused), failures);
        CheckImageGrid(failures);
        CheckDuotone(failures);
        const auto check = [&failures](const RgbaImage &image, std::uint32_t x, std::array<int, 3> expected, const char *name) {
            const auto actual = Sample(image, x, Extent / 2);
            for (std::size_t channel = 0; channel < 3; ++channel)
                if (std::abs(actual[channel] - expected[channel]) > 3)
                {
                    failures.push_back(std::string(name) + ": " + std::to_string(actual[0]) + ',' +
                                       std::to_string(actual[1]) + ',' + std::to_string(actual[2]));
                    return;
                }
        };
        if (first.valid() && reused.valid())
        {
            check(first.get(), 16, {255, 0, 0}, "left pixel of the 2x1 image");
            check(first.get(), Extent - 16, {0, 0, 255}, "right pixel of the 2x1 image");
            check(reused.get(), Extent / 2, {255, 255, 0}, "new pixels in a reused slot");
        }
        else
            failures.push_back("No captures were taken.");
        for (const auto &failure : failures)
            std::cerr << "Pixel image test: " << failure << '\n';
        std::cout << (failures.empty() ? "Pixel image tests passed.\n" : "Pixel image tests failed.\n");
        return failures.empty() ? 0 : 1;
    }
    catch (const std::exception &error)
    {
        std::cerr << "Pixel image test failed: " << error.what() << '\n';
        return 1;
    }
}

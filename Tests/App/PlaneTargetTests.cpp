#include "PlaneTargetTests.h"
#include "PhantomCore.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr std::uint32_t Width = 256, Height = 128;
    constexpr float PlaneSide = 64;
    // Larger than the plane at either of its sizes, so the whole plane has the sprite's colour.
    constexpr Rect Covering{-200, -200, 400, 400};
    constexpr Size Resized{80, 64};
    constexpr Color Green{0, 1, 0, 1}, Blue{0, 0, 1, 1}, Red{1, 0, 0, 1};
    // Neither a plane's colour nor one of the mark's.
    constexpr ClearColor Clear{0.0F, 0.0F, 0.5F, 1.0F};
    using Rgb = std::array<int, 3>;
    constexpr Rgb GreenPixel{0, 255, 0}, BluePixel{0, 0, 255}, RedPixel{255, 0, 0}, ClearPixel{0, 0, 128};
    constexpr int ColourTolerance = 2;
    struct Pixel
    {
        std::uint32_t x, y;
    };
    // The left and right planes, and two points of the plane between them: of its mark, one on a magenta stripe
    // near the top left corner and one on the black band left of the words.
    constexpr Pixel LeftPoint{32, 64}, RightPoint{224, 64}, StripePoint{69, 5}, BandPoint{69, 53};
    // The blocks a renderer holds before its client makes anything: its two glyph atlases (screen and texture text).
    constexpr std::uint32_t RendererBlocks = 2;
#if defined(PHANTOMCORE_DEVELOPMENT_DISPLAY)
    constexpr Rgb StripeWithoutTarget{255, 0, 255}, BandWithoutTarget{0, 0, 0};
    // The mark's texture set holds one more from the start.
    constexpr std::uint32_t MarkBlocks = 1;
#else
    constexpr Rgb StripeWithoutTarget = ClearPixel, BandWithoutTarget = ClearPixel;
    constexpr std::uint32_t MarkBlocks = 0;
#endif
    constexpr std::string_view NoTargetRecord = "Visual2D plane has no render target";
    constexpr std::size_t MostTargets = 4096;
    constexpr double TimeLimitSeconds = 60;

    // The frames of the scenario, in order.
    constexpr unsigned FillFrame = 2;        // The heap fills, and the third plane is submitted from here on.
    constexpr unsigned ReleaseFrame = 7;     // One descriptor is released after this frame's planes.
    constexpr unsigned RefillFrame = 9;      // The heap fills again after this frame's planes.
    constexpr unsigned ResizeFrame = 10;     // The third plane's Canvas changes size.
    // The resized plane's old target leaves with the frames that drew it; with room to spare.
    constexpr unsigned LastFrame = ResizeFrame + 8;

    // What the third plane shows in a frame.
    enum class Third
    {
        NotSubmitted,
        WithoutTarget,
        Drawn,
        // Without a target until the old one's descriptor returns, then drawn: either is right for the frame.
        Returning,
    };

    struct Frame
    {
        unsigned number{};
        Third third{};
        std::size_t records{};
        std::shared_future<RgbaImage> image;
    };

    // Keeps the engine's records; the other reports end the run as the engine's own handling would.
    class RecordingSink final : public IEngineDiagnosticSink
    {
    public:
        explicit RecordingSink(std::vector<std::string> &records) : records_(records) {}
        void OnEngineRecord(const std::string_view line) noexcept override
        {
            try
            {
                records_.emplace_back(line);
            }
            catch (...) // style-allow(catch): a sink must not throw; a lost record fails the test's count instead.
            {
            }
        }
        void OnGraphicsDeviceLost(const GraphicsDeviceLossReport &) noexcept override {}
        FatalErrorPresentation OnFatalError(std::string_view) noexcept override { return FatalErrorPresentation::Handled; }
        void OnMainLoopStalled(const MainLoopStallReport &) noexcept override {}
        void OnMainLoopResumed(double) noexcept override {}

    private:
        std::vector<std::string> &records_;
    };

    class PlaneClient final : public IGameClient
    {
    public:
        PlaneClient(std::vector<std::string> &failures, std::vector<Frame> &frames, RecordingSink &sink,
                    const std::vector<std::string> &records)
            : failures_(failures), frames_(frames), sink_(sink), records_(records) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = Width;
            config.windowHeight = Height;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.clearColor = Clear;
            config.renderRateMode = RenderRateMode::Unlimited;
            config.diagnostics.sink = &sink_;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            rendering_ = services.visual2DRendering.Get();
            textures_ = &services.meshRendering->Textures();
            const TextureDescriptorUsage start = textures_->DescriptorUsage();
            std::cout << "Plane targets: " << start.blocksInUse << " blocks and " << start.renderTargetDescriptorsInUse
                      << " render-target descriptors in use at start\n";
            Expect(start.blocksInUse == RendererBlocks + MarkBlocks && start.renderTargetDescriptorsInUse == 0,
                   "A development build's mark holds one block from the start, and a Release build has none for it.");
            Fill(left_, Green);
            Fill(right_, Blue);
            Fill(third_, Red);
            camera_.SetOrthographic(4, 2, .1F, 10);
        }
        bool Update(const UpdateContext &context) override
        {
            if (context.totalSeconds > TimeLimitSeconds)
            {
                failures_.push_back("The scenario took too long at frame " + std::to_string(frame_) + ".");
                return false;
            }
            return frame_ <= LastFrame;
        }
        void Render(const RenderContext &context) override
        {
            if (frame_ > LastFrame)
                return;
            if (frame_ == FillFrame)
                FillHeap();
            if (frame_ == ResizeFrame)
                third_.SetFixedLogicalSize(Resized);
            const Float4x4 view = camera_.ViewProjectionMatrix();
            // The third plane is the last submission: the two before it keep the targets they have.
            rendering_->SubmitPlane(left_, context, TranslationMatrix(-1.5F, 0, 2), {1, 2}, view);
            rendering_->SubmitPlane(right_, context, TranslationMatrix(1.5F, 0, 2), {1, 2}, view);
            if (frame_ >= FillFrame)
                rendering_->SubmitPlane(third_, context, TranslationMatrix(0, 0, 2), {2, 2}, view);
            frames_.push_back({frame_, ThirdOf(frame_), NoTargetRecords(), context.ReadImage()});
            if (frame_ == ReleaseFrame)
                ReleaseOne();
            if (frame_ == RefillFrame)
                FillHeap();
            ++frame_;
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override { held_.clear(); }

    private:
        [[nodiscard]] static constexpr Third ThirdOf(const unsigned frame) noexcept
        {
            if (frame < FillFrame)
                return Third::NotSubmitted;
            if (frame <= ReleaseFrame)
                return Third::WithoutTarget;
            if (frame < ResizeFrame)
                return Third::Drawn;
            if (frame == ResizeFrame)
                return Third::WithoutTarget;
            return frame == LastFrame ? Third::Drawn : Third::Returning;
        }
        void Expect(const bool held, const std::string_view what)
        {
            if (!held)
                failures_.emplace_back(what);
        }
        static void Fill(Visual2DCanvas &canvas, const Color colour)
        {
            CreateSprite(canvas.Root(), Covering).GetComponent<SpriteVisualComponent>()->SetTint(colour);
        }
        [[nodiscard]] std::size_t NoTargetRecords() const
        {
            std::size_t count = 0;
            for (const std::string &record : records_)
                count += record.find(NoTargetRecord) != std::string::npos ? 1 : 0;
            return count;
        }
        // Holds render targets until the heap has no descriptor for another: the call that finds none returns its
        // reason, and nothing ends.
        void FillHeap()
        {
            const std::size_t before = held_.size();
            std::string reason;
            while (reason.empty() && held_.size() < MostTargets)
            {
                auto made = rendering_->CreateCanvasRenderTarget(1, 1);
                if (auto *const target = std::get_if<RenderTargetTextureHandle>(&made))
                    held_.push_back(std::move(*target));
                else
                    reason = std::get<std::string>(made);
            }
            const TextureDescriptorUsage usage = textures_->DescriptorUsage();
            std::cout << "Plane targets: the heap was full after " << held_.size() - before << " more render targets ("
                      << reason << ")\n";
            Expect(!reason.empty(), "A render target that finds no descriptor returns its reason.");
            Expect(usage.blocksInUse == usage.blockCapacity &&
                       usage.renderTargetDescriptorsInUse == usage.renderTargetDescriptorCapacity,
                   "The heap is full when a render target is refused.");
        }
        // A target no frame drew into: its descriptor is free at once.
        void ReleaseOne()
        {
            if (held_.empty())
            {
                failures_.emplace_back("No render target is held to release.");
                return;
            }
            held_.pop_back();
        }

        std::vector<std::string> &failures_;
        std::vector<Frame> &frames_;
        RecordingSink &sink_;
        const std::vector<std::string> &records_;
        Visual2DRenderSystem *rendering_{};
        TextureManager *textures_{};
        std::vector<RenderTargetTextureHandle> held_;
        Visual2DCanvas left_{Size{PlaneSide, PlaneSide}, CanvasScaleMode::Fixed};
        Visual2DCanvas right_{Size{PlaneSide, PlaneSide}, CanvasScaleMode::Fixed};
        Visual2DCanvas third_{Size{PlaneSide, PlaneSide}, CanvasScaleMode::Fixed};
        Camera camera_;
        unsigned frame_{};
    };

    [[nodiscard]] Rgb Sample(const RgbaImage &image, const Pixel point)
    {
        const std::size_t at = (static_cast<std::size_t>(point.y) * image.width + point.x) * 4;
        return {image.pixels.at(at), image.pixels.at(at + 1), image.pixels.at(at + 2)};
    }

    [[nodiscard]] bool Shows(const RgbaImage &image, const Pixel point, const Rgb colour)
    {
        const Rgb drawn = Sample(image, point);
        bool same = true;
        for (std::size_t channel = 0; channel < drawn.size(); ++channel)
            same = same && std::abs(drawn[channel] - colour[channel]) <= ColourTolerance;
        return same;
    }

    [[nodiscard]] bool ThirdShows(const RgbaImage &image, const Third third)
    {
        const bool drawn = Shows(image, StripePoint, RedPixel) && Shows(image, BandPoint, RedPixel);
        const bool without =
            Shows(image, StripePoint, StripeWithoutTarget) && Shows(image, BandPoint, BandWithoutTarget);
        const bool empty = Shows(image, StripePoint, ClearPixel) && Shows(image, BandPoint, ClearPixel);
        if (third == Third::Returning)
            return drawn || without;
        if (third == Third::Drawn)
            return drawn;
        return third == Third::WithoutTarget ? without : empty;
    }

    // The record has one line from the first frame without a target, and a second from the resized plane's.
    [[nodiscard]] constexpr std::size_t RecordsBy(const unsigned frame) noexcept
    {
        if (frame < FillFrame)
            return 0;
        return frame < ResizeFrame ? 1 : 2;
    }

    void Check(std::vector<std::string> &failures, const Frame &frame)
    {
        const RgbaImage &image = frame.image.get();
        const std::string at = " (frame " + std::to_string(frame.number) + ")";
        if (image.width != Width || image.height != Height)
        {
            failures.push_back("The window has another size" + at + ".");
            return;
        }
        if (!Shows(image, LeftPoint, GreenPixel) || !Shows(image, RightPoint, BluePixel))
            failures.push_back("A plane that has its target is drawn whatever the third plane finds" + at + ".");
        if (!ThirdShows(image, frame.third))
        {
            const Rgb stripe = Sample(image, StripePoint), band = Sample(image, BandPoint);
            failures.push_back("The third plane shows " + std::to_string(stripe[0]) + " " + std::to_string(stripe[1]) + " " +
                               std::to_string(stripe[2]) + " and " + std::to_string(band[0]) + " " +
                               std::to_string(band[1]) + " " + std::to_string(band[2]) + at + ".");
        }
        if (frame.records != RecordsBy(frame.number))
            failures.push_back("The record has " + std::to_string(frame.records) + " lines for planes without a target" +
                               at + ".");
    }
} // namespace

int TestPlaneTargets()
{
    std::vector<std::string> failures;
    std::vector<Frame> frames;
    std::vector<std::string> records;
    RecordingSink sink(records);
    std::packaged_task<int()> run([&] {
        GraphicsDiagnostics diagnostics;
        const int result =
            RunWithGraphicsDiagnostics(std::make_unique<PlaneClient>(failures, frames, sink, records), diagnostics);
        for (const auto &message : diagnostics.messages)
            failures.push_back("GPU: " + message.description);
        return result != 0 || diagnostics.status == GraphicsDiagnostics::Status::ReadFailed ? 1 : 0;
    });
    auto exitCode = run.get_future();
    std::jthread(std::move(run)).join();
    if (exitCode.get() != 0)
        failures.push_back("The engine run failed.");
    if (frames.size() != LastFrame + 1)
        failures.push_back("The scenario ran " + std::to_string(frames.size()) + " frames.");
    for (const Frame &frame : frames)
        Check(failures, frame);
    for (const std::string &failure : failures)
        std::cerr << "FAILED: " << failure << '\n';
    if (failures.empty())
        std::cout << "Plane target tests passed.\n";
    return failures.empty() ? 0 : 1;
}

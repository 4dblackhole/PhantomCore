#include "ReleasedImageDeviceTests.h"
#include "PhantomCore.h"
#include "../TestRenderTarget.h"
#include "TestPng.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    using Rgba = TestPng::Rgba;
    constexpr std::uint32_t Extent = 64;
    // The side of the file whose steps share a slot, large enough to be read smaller.
    constexpr std::uint32_t LargeSide = 512;
    constexpr ImageFit SmallFit{Extent, Extent};
    constexpr std::uint32_t MiddleSide = 256;
    constexpr ImageFit MiddleFit{MiddleSide, MiddleSide};
    constexpr std::size_t KeptImages = 32;
    // Frames well past the frame ring (FrameCount + 1 render indices).
    constexpr unsigned RingMargin = 5;
    constexpr int ColourTolerance = 2;
    constexpr Rgba Red{220, 20, 30, 255}, Green{20, 200, 40, 255}, Blue{30, 40, 210, 255}, Grey{120, 120, 120, 255};
    // Churn: four times as many files as are kept, let go and taken again in a changing order.
    constexpr std::size_t ChurnFiles = 4 * KeptImages;
    constexpr unsigned ChurnFrames = 200, ChurnPerFrame = 20;
    // Files next to each other differ in size.
    [[nodiscard]] constexpr std::uint32_t ChurnSide(const std::size_t file) noexcept
    {
        return Extent - static_cast<std::uint32_t>(file % 7);
    }
    // Files held at once while the blocks run low: past what the free slots, the open page and the kept images give.
    constexpr std::size_t LowFiles = 512;
    // Work that keeps the GPU busy before it draws the screen, so the next frame's changes meet a frame still running.
    constexpr std::uint32_t BusySide = 2048;
    constexpr int BusyLayers = 4'000;
    // The renderer keeps this many descriptor blocks for what cannot be given back.
    constexpr std::uint32_t ReservedBlocks = 4;
    // A run that waits this long for a step is stuck.
    constexpr std::uint64_t MostFrames = 20'000;

    [[nodiscard]] std::uint64_t ChainBytes(const std::uint32_t side)
    {
        return MipChainBytes(MipLevelsOf(side, side));
    }
    // Room for the kept small images, or for a large one and some of them.
    constexpr std::uint64_t KeptBytes = 2'000'000;

    struct Capture
    {
        std::string_view what;
        Rgba colour;
        std::shared_future<RgbaImage> image;
    };

    void WriteSolid(const std::filesystem::path &path, const std::uint32_t side, const Rgba colour)
    {
        TestPng::Write(path, side, side, [colour](std::uint32_t, std::uint32_t) { return colour; });
    }

    // One step of the scenario per rendered frame: a step that returns false runs again next frame.
    class KeptImageClient final : public IGameClient
    {
    public:
        KeptImageClient(std::vector<std::string> &failures, std::filesystem::path directory,
                        std::vector<Capture> &captures, const ReleasedImageLimits limits)
            : failures_(failures), directory_(std::move(directory)), captures_(captures), limits_(limits) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = Extent;
            config.windowHeight = Extent;
            config.autoExitAfterRenderedFrames = MostFrames;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            // The next frame follows at once, while the GPU still works on this one.
            config.renderRateMode = RenderRateMode::Unlimited;
            config.releasedImages = limits_;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            rendering_ = services.visual2DRendering.Get();
            textures_ = &services.meshRendering->Textures();
            screen_.Initialize(*rendering_, {static_cast<float>(Extent), static_cast<float>(Extent)});
            sprite_ = &CreateSprite(canvas_.Root(), {-32, -32, 64, 64}, {});
            // Made without an image it has a panel's colour, which would tint the images shown later.
            sprite_->GetComponent<SpriteVisualComponent>()->SetTint({1.0F, 1.0F, 1.0F, 1.0F});
            for (int layer = 0; layer < BusyLayers; ++layer)
                static_cast<void>(CreatePanel(busy_.Root(), {-1024, -1024, 2048, 2048}, "Layer"));
            busyTarget_ = RequireRenderTarget(rendering_->CreateCanvasRenderTarget(BusySide, BusySide));
            Expect(Kept() == 0, "A new renderer keeps nothing.");
            if (limits_.images == 0)
                PlanWithoutLimits();
            else
                Plan();
        }
        bool Update(const UpdateContext &) override { return next_ < steps_.size(); }
        void Render(const RenderContext &context) override
        {
            capture_.reset();
            busyFrame_ = false;
            if (next_ < steps_.size() && steps_[next_]())
                ++next_;
            const ReleasedImageStatistics kept = rendering_->ReleasedImages();
            if (kept.images > limits_.images || kept.bytes > limits_.bytes)
                failures_.push_back("The kept images are over their limits in step " + std::to_string(next_) + ".");
            if (busyFrame_)
                context.visual2DRendering->RenderToTexture(busy_, busyTarget_, context);
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas_, context, {}, 0);
            if (capture_)
                captures_.push_back({capture_->first, capture_->second, context.ReadImage()});
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            if (next_ != steps_.size())
                failures_.push_back("The scenario stopped at step " + std::to_string(next_) + ".");
            if (rendering_ != nullptr && rendering_->UnknownImageDraws() != 0)
                failures_.push_back("A draw named a released image.");
            sprite_ = nullptr;
            lease_.Reset();
            small_.Reset();
            held_.clear();
            busyTarget_.reset();
            screen_.Shutdown();
        }

    private:
        using Step = std::function<bool()>;

        void Do(std::function<void()> step)
        {
            steps_.push_back([step = std::move(step)] {
                step();
                return true;
            });
        }
        void Wait(const unsigned frames)
        {
            for (unsigned frame = 0; frame < frames; ++frame)
                Do([] {});
        }

        void PlanWithoutLimits()
        {
            const auto file = File("plain.png", Extent, Red);
            Do([this, file] {
                lease_ = Lease(file);
                lease_.Reset();
                Expect(Kept() == 0, "Without limits a released image is not kept.");
                lease_ = Lease(file);
                Expect(Hits() == 0 && lease_, "It is read again.");
                Show(lease_, "read again without limits", Red);
            });
            Do([this] { Hide(); });
        }

        void Plan()
        {
            PlanReuse();
            PlanOutdatedFiles();
            PlanSharedSlots();
            PlanEvictionInFlight();
            PlanChurn();
            PlanLowBlocks();
        }

        // 1. Let go and taken again, also in the same frame and while the frame that drew it runs: the same texture
        //    under a new handle, without a read.
        void PlanReuse()
        {
            const auto file = File("reuse.png", Extent, Red);
            Do([this, file] {
                lease_ = Lease(file);
                Show(lease_, "read from its file", Red);
            });
            Do([this, file] {
                const ImageHandle first = lease_.Get();
                Hide();
                Expect(Kept() == 1 && rendering_->ReleasedImages().bytes == ChainBytes(Extent),
                       "A released file image is kept with its whole chain's bytes.");
                Expect(!rendering_->GetImageSize(first), "Its old handle names nothing.");
                lease_ = Take(file);
                Expect(Hits() == 1 && Kept() == 0, "The same file takes the kept image.");
                Expect(IsReady(lease_), "A kept image is there at once, without a read.");
                Expect(lease_.Get().value != first.value, "Under a new handle.");
                Show(lease_, "taken again", Red);
            });
            Do([this] {
                Hide();
                Expect(Kept() == 1 && Hits() == 1, "Let go again, it is kept again.");
            });
        }

        // 2. A file changed, broken or deleted while its image was kept.
        void PlanOutdatedFiles()
        {
            const auto file = directory_ / "reuse.png";
            Do([this, file] {
                Rewrite(file, [&file] { WriteSolid(file, Extent, Green); });
                lease_ = Take(file);
                Expect(!IsReady(lease_), "A changed file must be read again.");
                Expect(Kept() == 0 && Hits() == 1, "Its older image is given up, and is no hit.");
            });
            // The frames read it, as a game's do.
            WaitUntilReady();
            Do([this] { Show(lease_, "changed on disk", Green); });
            Do([this, file] {
                Hide();
                Rewrite(file, [&file] { WriteSolid(file, Extent, Blue); });
                lease_ = Lease(file);
                Expect(Hits() == 1, "A changed file read at once is no hit either.");
                Show(lease_, "changed on disk, read at once", Blue);
            });
            Do([this, file] {
                Hide();
                Rewrite(file, [&file] { std::ofstream(file, std::ios::binary | std::ios::trunc) << "no image"; });
                Expect(!Lease(file) && Kept() == 0, "A file broken meanwhile gives its reason, not the older image.");
                WriteSolid(file, Extent, Red);
                lease_ = Lease(file);
                Expect(static_cast<bool>(lease_), "Mended, it loads.");
                Hide();
                std::filesystem::remove(file);
                Expect(!Lease(file) && Kept() == 0, "A deleted file gives up its image and does not load.");
            });
        }

        // 3. Steps of one file: a slot two handles share is kept once, and remembers the step it was read at.
        void PlanSharedSlots()
        {
            const auto file = File("large.png", LargeSide, Grey);
            Do([this, file] {
                hits_ = Hits();
                lease_ = Lease(file);
                small_ = Lease(file, SmallFit);
                Expect(Width(small_) == LargeSide, "The small step borrows the file-size read.");
                lease_.Reset();
                Expect(Kept() == 0, "A slot still in use is not kept.");
                small_.Reset();
                Expect(Kept() == 1 && rendering_->ReleasedImages().bytes == ChainBytes(LargeSide),
                       "A shared texture is kept, and counted, once.");
                small_ = Lease(file, SmallFit);
                Expect(Width(small_) == LargeSide && Hits() == hits_ + 1, "A kept larger read serves the small step.");
                small_.Reset();
                lease_ = Lease(file);
                Expect(Width(lease_) == LargeSide && Hits() == hits_ + 2,
                       "Kept again by the small step, it is still the file-size read.");
                Show(lease_, "kept by a smaller step", Grey);
            });
            const auto reduced = File("reduced.png", LargeSide, Blue);
            Do([this, reduced] {
                Hide();
                lease_ = Lease(reduced, SmallFit);
                Expect(Width(lease_) == Extent, "Alone, the small step reads the file smaller.");
                lease_.Reset();
                lease_ = Lease(reduced);
                Expect(Width(lease_) == LargeSide && Hits() == hits_ + 2,
                       "A kept small read never serves the file's size.");
                lease_.Reset();
                small_ = Lease(reduced, SmallFit);
                Expect(Width(small_) == Extent && Hits() == hits_ + 3,
                       "Of two kept reads the small step takes its own.");
                Show(small_, "its own step of two", Blue);
            });
            const auto middle = File("middle.png", LargeSide, Green);
            Do([this, middle] {
                HideSmall();
                hits_ = Hits();
                lease_ = Lease(middle, MiddleFit);
                lease_.Reset();
                small_ = Lease(middle, SmallFit);
                Expect(Width(small_) == MiddleSide && Hits() == hits_ + 1, "A kept middle step serves the small one.");
                small_.Reset();
                lease_ = Lease(middle, MiddleFit);
                Expect(Width(lease_) == MiddleSide && Hits() == hits_ + 2,
                       "Kept again by the small step, it still serves the step it was read at.");
                lease_.Reset();
            });
        }

        // 4. An image drawn last frame, let go, pushed out by others and its slot wanted at once: the frame still
        //    running must not see the next image.
        void PlanEvictionInFlight()
        {
            const auto file = File("in-flight.png", Extent, Red);
            std::vector<std::filesystem::path> others;
            for (std::size_t i = 0; i < 2 * KeptImages; ++i)
                others.push_back(File("other-" + std::to_string(i) + ".png", Extent, Green));
            for (int round = 0; round < 3; ++round)
            {
                Do([this, file] {
                    lease_ = Lease(file);
                    busyFrame_ = true;
                    Show(lease_, "pushed out while its frame runs", Red);
                });
                Do([this, others, file] {
                    Hide();
                    for (const auto &other : others)
                        Lease(other).Reset();
                    for (const auto &other : others)
                        held_.push_back(Lease(other));
                    const std::uint64_t hits = Hits();
                    Lease(file).Reset();
                    Expect(Hits() == hits, "The image was pushed out.");
                });
                Do([this] { held_.clear(); });
            }
        }

        // 5. Churn at several times the limits: they hold after every release, the blocks stop growing and no read is
        //    lost.
        void PlanChurn()
        {
            for (std::size_t i = 0; i < ChurnFiles; ++i)
                churn_.push_back(File("churn-" + std::to_string(i) + ".png", ChurnSide(i), Grey));
            for (unsigned frame = 0; frame < ChurnFrames; ++frame)
                Do([this, frame] {
                    if (frame == ChurnFrames / 4)
                        churnBlocks_ = Blocks();
                    for (unsigned i = 0; i < ChurnPerFrame; ++i)
                    {
                        random_ = random_ * 1'664'525U + 1'013'904'223U;
                        // Half the requests come back to a few files, as screens do.
                        const std::size_t range = (random_ & 0x100U) != 0 ? KeptImages / 2 : ChurnFiles;
                        const std::size_t file = (random_ >> 12) % range;
                        const auto start = std::chrono::steady_clock::now();
                        const std::uint64_t hits = Hits();
                        ImageLease lease = Lease(churn_[file]);
                        Expect(Width(lease) == ChurnSide(file), "Churn gave another image.");
                        lease.Reset();
                        const double micros =
                            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
                        const bool hit = Hits() != hits;
                        (hit ? hitMicros_ : readMicros_) += micros;
                        ++(hit ? churnHits_ : churnReads_);
                        const ReleasedImageStatistics kept = rendering_->ReleasedImages();
                        Expect(kept.images <= limits_.images && kept.bytes <= limits_.bytes, "Churn broke the limits.");
                    }
                });
            Do([this] {
                Expect(churnHits_ > 0 && churnReads_ > 0, "Churn both reuses and reads.");
                Expect(Blocks() == churnBlocks_, "Churn keeps taking descriptor blocks: " + std::to_string(churnBlocks_) +
                                                     " then " + std::to_string(Blocks()));
                const auto each = [](const double micros, const std::size_t count) {
                    return micros / static_cast<double>(std::max<std::size_t>(count, 1));
                };
                std::cout << "Kept image churn: " << churnHits_ << " reused at " << each(hitMicros_, churnHits_)
                          << " us, " << churnReads_ << " read at " << each(readMicros_, churnReads_) << " us, " << Blocks()
                          << " blocks\n";
            });
        }

        // 6. Few descriptor blocks left: new images take the slots of kept ones before another page, and only then
        //    the reserve.
        void PlanLowBlocks()
        {
            for (std::size_t i = 0; i < LowFiles; ++i)
                low_.push_back(File("low-" + std::to_string(i) + ".png", 1, Grey));
            Do([this] {
                const std::array<std::uint8_t, 4> pixel{255, 255, 255, 255};
                const std::uint32_t capacity = textures_->DescriptorUsage().blockCapacity;
                while (Blocks() + ReservedBlocks < capacity)
                    blocks_.push_back(std::get<TextureSetHandle>(textures_->TryCreateTextureSet(1, 1, pixel)));
                Expect(Kept() > 0, "Images are kept when the blocks run low.");
            });
            Wait(RingMargin);
            Do([this] {
                const std::uint32_t before = Blocks();
                std::size_t loaded = 0;
                while (loaded < low_.size() && Blocks() == before)
                {
                    const std::size_t kept = Kept();
                    held_.push_back(Lease(low_[loaded++]));
                    Expect(static_cast<bool>(held_.back()), "An image must load while the reserve is there.");
                    Expect(Blocks() == before || kept == 0, "A page took a reserved block while images were kept.");
                }
                Expect(Blocks() == before + 1 && Kept() == 0, "Once nothing is kept the next page takes a block.");
            });
            Do([this] {
                held_.clear();
                blocks_.clear();
            });
            Wait(RingMargin);
        }

        // Polls lease_ every frame until its image is read and uploaded.
        void WaitUntilReady()
        {
            steps_.push_back([this] { return IsReady(lease_); });
        }
        [[nodiscard]] bool IsReady(const ImageLease &lease) const
        {
            const ImagePreparationStatus status = screen_.GetImageStatus(lease.Get());
            const auto *const state = std::get_if<ImagePreparation>(&status);
            return state != nullptr && *state == ImagePreparation::Ready;
        }
        [[nodiscard]] std::filesystem::path File(const std::string &name, const std::uint32_t side, const Rgba colour)
        {
            const auto path = directory_ / name;
            WriteSolid(path, side, colour);
            return path;
        }
        // Changes a file's content and makes sure its write time differs, however fast the test runs.
        static void Rewrite(const std::filesystem::path &file, const std::function<void()> &write)
        {
            const auto before = std::filesystem::last_write_time(file);
            write();
            std::filesystem::last_write_time(file, before + std::chrono::seconds(1));
        }
        // A lease as a game takes it: its image is read on the worker and arrives with a later frame.
        [[nodiscard]] ImageLease Take(const std::filesystem::path &path, const ImageFit fit = {})
        {
            auto leased = screen_.TryLeaseImage(path, fit);
            auto *const lease = std::get_if<ImageLease>(&leased);
            return lease != nullptr ? std::move(*lease) : ImageLease{};
        }
        // The same, read and uploaded when this returns: an image let go before it was read is not kept, and the steps
        // here are about the kept ones.
        [[nodiscard]] ImageLease Lease(const std::filesystem::path &path, const ImageFit fit = {})
        {
            ImageLease lease = Take(path, fit);
            rendering_->FinishImageLoads();
            return lease;
        }
        void Show(const ImageLease &lease, const std::string_view what, const Rgba colour)
        {
            sprite_->GetComponent<SpriteVisualComponent>()->SetImage(lease.Get());
            capture_ = {what, colour};
        }
        void Hide()
        {
            sprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
            lease_.Reset();
        }
        void HideSmall()
        {
            sprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
            small_.Reset();
        }
        [[nodiscard]] std::uint32_t Width(const ImageLease &lease) const
        {
            const auto size = rendering_->GetImageSize(lease.Get());
            return size ? static_cast<std::uint32_t>(size->width) : 0;
        }
        [[nodiscard]] std::size_t Kept() const { return rendering_->ReleasedImages().images; }
        [[nodiscard]] std::uint64_t Hits() const { return rendering_->ReleasedImages().hits; }
        [[nodiscard]] std::uint32_t Blocks() const { return textures_->DescriptorUsage().blocksInUse; }
        void Expect(const bool condition, const std::string &failure)
        {
            if (!condition)
                failures_.push_back(failure);
        }

        std::vector<std::string> &failures_;
        std::filesystem::path directory_;
        std::vector<Capture> &captures_;
        ReleasedImageLimits limits_;
        Visual2DRenderSystem *rendering_{};
        TextureManager *textures_{};
        std::vector<Step> steps_;
        std::size_t next_{};
        // What this frame shows, when it is to be read back.
        std::optional<std::pair<std::string_view, Rgba>> capture_;
        std::uint64_t hits_{};
        std::vector<std::filesystem::path> churn_, low_;
        std::uint32_t random_{1};
        std::uint32_t churnBlocks_{};
        std::size_t churnHits_{}, churnReads_{};
        double hitMicros_{}, readMicros_{};
        std::vector<TextureSetHandle> blocks_;
        ScreenVisual2DManager screen_;
        // Declared before the Canvas, whose sprite draws the leased images: the Canvas goes first.
        std::vector<ImageLease> held_;
        ImageLease lease_, small_;
        Visual2DCanvas busy_{{BusySide, BusySide}};
        RenderTargetTextureHandle busyTarget_;
        bool busyFrame_{};
        Visual2DCanvas canvas_{{Extent, Extent}};
        Visual2DNode *sprite_{};
    };

    void Run(std::vector<std::string> &failures, const std::filesystem::path &directory,
             const ReleasedImageLimits limits)
    {
        std::vector<Capture> captures;
        std::packaged_task<int()> run([&] {
            GraphicsDiagnostics diagnostics;
            const int result = RunWithGraphicsDiagnostics(
                std::make_unique<KeptImageClient>(failures, directory, captures, limits), diagnostics);
            for (const auto &message : diagnostics.messages)
                failures.push_back("GPU: " + message.description);
            return result != 0 || diagnostics.status == GraphicsDiagnostics::Status::ReadFailed ? 1 : 0;
        });
        auto exitCode = run.get_future();
        std::jthread(std::move(run)).join();
        if (exitCode.get() != 0)
            failures.push_back("The engine run failed.");
        if (captures.empty())
            failures.push_back("No frame was read back.");
        for (const Capture &capture : captures)
        {
            const RgbaImage &image = capture.image.get();
            // The window may be larger than asked for; the sprite stays in its middle.
            const std::size_t centre = (static_cast<std::size_t>(image.height / 2) * image.width + image.width / 2) * 4;
            std::string drawn;
            bool same = true;
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                const int value = image.pixels.at(centre + channel);
                same = same && std::abs(value - capture.colour[channel]) <= ColourTolerance;
                drawn += " " + std::to_string(value);
            }
            if (!same)
                failures.push_back("The image " + std::string(capture.what) + " is drawn in another colour:" + drawn +
                                   " in a frame " + std::to_string(image.width) + " wide.");
        }
    }
} // namespace

int TestReleasedImageDevice()
{
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory =
        std::filesystem::temp_directory_path() / ("phantomcore-released-images-" + std::to_string(nonce));
    std::vector<std::string> failures;
    try
    {
        std::filesystem::create_directories(directory);
        // Twice: the second engine starts with nothing kept.
        Run(failures, directory, {KeptImages, KeptBytes});
        Run(failures, directory, {KeptImages, KeptBytes});
        Run(failures, directory, {});
    }
    catch (const std::exception &error)
    {
        failures.push_back(error.what());
    }
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    for (const auto &failure : failures)
        std::cerr << "Released image device test: " << failure << '\n';
    std::cout << (failures.empty() ? "Released image device tests passed.\n" : "Released image device tests failed.\n");
    return failures.empty() ? 0 : 1;
}

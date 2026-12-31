#include "ImageSlotReuseTests.h"
#include "PhantomCore.h"
#include "../TestRenderTarget.h"
#include "TestPng.h"

#include <Windows.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    using Rgba = TestPng::Rgba;
    constexpr std::uint32_t Extent = 64;
    constexpr int ColourTolerance = 2;
    constexpr Rgba Red{220, 20, 30, 255}, Green{20, 200, 40, 255}, Grey{120, 120, 120, 255};
    // Half a second between two frames: far longer than the GPU needs for one, so a slot that comes back between them
    // did not wait for frames to pass.
    constexpr double RenderRateHz = 2.0;
    // Work that keeps the GPU busy before it draws the screen: what the test does right after submitting the frame
    // meets a frame still running.
    constexpr std::uint32_t BusySide = 2048;
    constexpr int BusyLayers = 4'000;
    // How long the window stays minimized before images are released: several frames' worth.
    constexpr double StoppedSeconds = 1.5;
    constexpr int StoppedRounds = 300;
    constexpr std::size_t StoppedFiles = 200;
    // Rounds that release every slot at once and take them all again: the most slots that can wait to be reclaimed.
    constexpr int FullChurnRounds = 20;
    constexpr int FullFileChurnRounds = 3;
    constexpr double TimeLimitSeconds = 60.0;

    [[nodiscard]] std::vector<std::uint8_t> Solid(const Rgba colour)
    {
        const std::size_t count = static_cast<std::size_t>(Extent) * Extent;
        std::vector<std::uint8_t> pixels;
        pixels.reserve(count * 4);
        for (std::size_t pixel = 0; pixel < count; ++pixel)
            pixels.insert(pixels.end(), colour.begin(), colour.end());
        return pixels;
    }

    struct Capture
    {
        std::string_view what;
        Rgba colour;
        std::shared_future<RgbaImage> image;
    };

    // 1. Every pixel slot is taken. A busy frame draws one image red; another released while that frame is recorded does
    //    not give its slot back in it.
    // 2. Between the frames the red image is released too. Its slot is refused while the GPU works and given once it is
    //    done, before the next frame; the busy frame still shows red.
    // 3. Minimized, nothing is rendered: released slots come back at once, for pixels and for files. Every pixel slot,
    //    then a slot for every file, is released at once and taken again, round after round.
    class SlotReuseClient final : public IGameClient
    {
    public:
        SlotReuseClient(std::vector<std::string> &failures, std::vector<std::filesystem::path> files,
                        std::vector<Capture> &captures)
            : failures_(failures), files_(std::move(files)), captures_(captures) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = Extent;
            config.windowHeight = Extent;
            config.renderRateOverrideHz = RenderRateHz;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            rendering_ = services.visual2DRendering.Get();
            textures_ = &services.meshRendering->Textures();
            for (int layer = 0; layer < BusyLayers; ++layer)
                static_cast<void>(CreatePanel(busy_.Root(), {-1024, -1024, 2048, 2048}, "Layer"));
            busyTarget_ = RequireRenderTarget(rendering_->CreateCanvasRenderTarget(BusySide, BusySide));
            sprite_ = &CreateSprite(canvas_.Root(), {-32, -32, 64, 64}, {});
            sprite_->GetComponent<SpriteVisualComponent>()->SetTint({1, 1, 1, 1});
            while (others_.size() + 1 < MaxPixelImages)
                others_.push_back(Make(Grey));
            shown_ = Make(Red);
            Expect(shown_ && !Make(Grey), "Every pixel slot must be taken, and no more.");
            rendering_->ReleaseImage(others_.back());
            others_.back() = Make(Grey);
            Expect(static_cast<bool>(others_.back()), "A slot released before the first frame must come back at once.");
            Show(shown_);
        }
        bool Update(const UpdateContext &context) override
        {
            if (context.totalSeconds > TimeLimitSeconds)
            {
                failures_.push_back("The test stopped in step " + std::to_string(static_cast<int>(step_)) + ".");
                return false;
            }
            if (step_ == Step::BetweenFrames)
                ReuseBetweenFrames();
            else if (step_ == Step::Minimize)
            {
                ShowEngineWindow(SW_SHOWMINNOACTIVE);
                stoppedSince_ = context.totalSeconds;
                stoppedFrame_ = frame_;
                step_ = Step::Stopped;
            }
            else if (step_ == Step::Stopped && context.totalSeconds - stoppedSince_ >= StoppedSeconds)
                ReuseWhileStopped();
            return step_ != Step::Done;
        }
        void Render(const RenderContext &context) override
        {
            ++frame_;
            if (step_ == Step::BusyFrame)
            {
                rendering_->RenderToTexture(busy_, busyTarget_, context);
                rendering_->ReleaseImage(others_.back());
                others_.pop_back();
                Expect(!Make(Grey), "A slot released while a frame is recorded must not come back in it.");
                Draw(context, "of a frame still running when its slot was released", Red, Step::BetweenFrames);
            }
            else if (step_ == Step::NextFrame)
                Draw(context, "that took the released slot", Green, Step::Minimize);
            else if (step_ == Step::FrameAfterStop)
                Draw(context, "made while nothing was rendered", Red, Step::Done);
            else
                Submit(context);
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            if (step_ != Step::Done)
                failures_.push_back("The scenario did not finish.");
            if (rendering_ != nullptr && rendering_->UnknownImageDraws() != 0)
                failures_.push_back("A draw named a released image.");
            busyTarget_.reset();
        }

    private:
        enum class Step
        {
            BusyFrame,
            BetweenFrames,
            NextFrame,
            Minimize,
            Stopped,
            FrameAfterStop,
            Done
        };

        void ReuseBetweenFrames()
        {
            if (shown_)
            {
                Show({});
                rendering_->ReleaseImage(shown_);
                shown_ = {};
            }
            const ImageHandle next = Make(Green);
            if (!next)
            {
                ++refusals_;
                return;
            }
            Expect(frame_ == 1, "The slot came back only after " + std::to_string(frame_ - 1) +
                                    " more frames, not when the GPU was done.");
            std::cout << "Image slot reuse: refused " << refusals_ << " times while the GPU worked\n";
            shown_ = next;
            Show(shown_);
            others_.push_back(Make(Grey));
            Expect(static_cast<bool>(others_.back()), "Both released slots must come back with the same frame.");
            step_ = Step::NextFrame;
        }

        // Minimized: no frame is rendered, however long it lasts. Everything submitted is finished, so every released
        // slot comes back at once, and reading many files takes no further page.
        void ReuseWhileStopped()
        {
            Expect(frame_ == stoppedFrame_, "A minimized window must not render.");
            Show({});
            ChurnEverySlot();
            for (int round = 1; round <= StoppedRounds; ++round)
            {
                rendering_->ReleaseImage(shown_);
                shown_ = Make(round == StoppedRounds ? Red : Grey);
                if (!shown_)
                {
                    failures_.push_back("A slot released while nothing is rendered did not come back.");
                    break;
                }
            }
            const auto first = rendering_->LoadImageFile(files_.front());
            const std::uint32_t blocks = textures_->DescriptorUsage().blocksInUse;
            rendering_->ReleaseImage(std::get<ImageHandle>(first));
            for (const auto &file : files_)
            {
                const auto loaded = rendering_->LoadImageFile(file);
                if (const ImageHandle *const image = std::get_if<ImageHandle>(&loaded))
                    rendering_->ReleaseImage(*image);
                else
                    failures_.push_back("A file did not load while nothing is rendered.");
            }
            Expect(textures_->DescriptorUsage().blocksInUse == blocks,
                   "Loading and releasing files while nothing is rendered must not take descriptor blocks.");
            Show(shown_);
            ShowEngineWindow(SW_SHOWNOACTIVATE);
            step_ = Step::FrameAfterStop;
        }

        // Releases every pixel image at once and makes them all again, then the same with one image per file. Leaves
        // every pixel slot taken, as before, with shown_ one of them.
        void ChurnEverySlot()
        {
            for (int round = 0; round < FullChurnRounds; ++round)
            {
                rendering_->ReleaseImage(shown_);
                for (const ImageHandle image : others_)
                    rendering_->ReleaseImage(image);
                others_.clear();
                shown_ = Make(Grey);
                while (shown_ && others_.size() + 1 < MaxPixelImages)
                {
                    others_.push_back(Make(Grey));
                    if (!others_.back())
                        break;
                }
                if (!shown_ || !others_.back() || Make(Grey))
                {
                    failures_.push_back("Every pixel slot released at once must come back, and no more.");
                    return;
                }
            }
            std::optional<std::uint32_t> blocks;
            for (int round = 0; round < FullFileChurnRounds; ++round)
            {
                std::vector<ImageHandle> held;
                for (const auto &file : files_)
                {
                    const auto loaded = rendering_->LoadImageFile(file);
                    if (const ImageHandle *const image = std::get_if<ImageHandle>(&loaded))
                        held.push_back(*image);
                }
                Expect(held.size() == files_.size(), "Every file must load again after all were released.");
                // Read and uploaded while nothing is rendered; the loads around this churn are released unread.
                rendering_->FinishImageLoads();
                for (const ImageHandle image : held)
                    rendering_->ReleaseImage(image);
                const std::uint32_t now = textures_->DescriptorUsage().blocksInUse;
                Expect(!blocks || *blocks == now, "Taking every file slot again must not take descriptor blocks.");
                blocks = now;
            }
            std::cout << "Image slot churn: " << FullChurnRounds << " rounds of " << MaxPixelImages << " pixel slots, "
                      << FullFileChurnRounds << " of " << files_.size() << " file slots\n";
        }

        void Draw(const RenderContext &context, const std::string_view what, const Rgba colour, const Step next)
        {
            Submit(context);
            captures_.push_back({what, colour, context.ReadImage()});
            step_ = next;
        }
        void Submit(const RenderContext &context)
        {
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            rendering_->SubmitScreen(canvas_, context, {}, 0);
        }
        // The engine's window belongs to this thread, which the client's calls run on.
        static void ShowEngineWindow(const int command)
        {
            EnumThreadWindows(
                GetCurrentThreadId(),
                [](const HWND window, const LPARAM how) -> BOOL {
                    if (GetWindow(window, GW_OWNER) == nullptr)
                        ShowWindow(window, static_cast<int>(how));
                    return TRUE;
                },
                command);
        }
        void Show(const ImageHandle image) { sprite_->GetComponent<SpriteVisualComponent>()->SetImage(image); }
        // A pixel image, or an empty handle when no slot is free.
        [[nodiscard]] ImageHandle Make(const Rgba colour)
        {
            const auto made = rendering_->CreatePixelImage(Extent, Extent, Solid(colour));
            const ImageHandle *const image = std::get_if<ImageHandle>(&made);
            return image != nullptr ? *image : ImageHandle{};
        }
        void Expect(const bool condition, const std::string &failure)
        {
            if (!condition)
                failures_.push_back(failure);
        }

        std::vector<std::string> &failures_;
        std::vector<std::filesystem::path> files_;
        std::vector<Capture> &captures_;
        Visual2DRenderSystem *rendering_{};
        TextureManager *textures_{};
        Visual2DCanvas canvas_{{Extent, Extent}};
        Visual2DNode *sprite_{};
        Visual2DCanvas busy_{{BusySide, BusySide}};
        RenderTargetTextureHandle busyTarget_;
        // The image the sprite draws, and the ones that only hold the other slots.
        ImageHandle shown_;
        std::vector<ImageHandle> others_;
        Step step_{Step::BusyFrame};
        std::uint64_t frame_{}, stoppedFrame_{};
        std::uint64_t refusals_{};
        double stoppedSince_{};
    };
} // namespace

int TestImageSlotReuse()
{
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory = std::filesystem::temp_directory_path() / ("phantomcore-slot-reuse-" + std::to_string(nonce));
    std::vector<std::string> failures;
    try
    {
        std::filesystem::create_directories(directory);
        std::vector<std::filesystem::path> files;
        for (std::size_t file = 0; file < StoppedFiles; ++file)
        {
            files.push_back(directory / ("file-" + std::to_string(file) + ".png"));
            TestPng::Write(files.back(), 2, 2, [](std::uint32_t, std::uint32_t) { return Grey; });
        }
        std::vector<Capture> captures;
        std::packaged_task<int()> run([&] {
            GraphicsDiagnostics diagnostics;
            const int result =
                RunWithGraphicsDiagnostics(std::make_unique<SlotReuseClient>(failures, files, captures), diagnostics);
            for (const auto &message : diagnostics.messages)
                failures.push_back("GPU: " + message.description);
            return result != 0 || diagnostics.status == GraphicsDiagnostics::Status::ReadFailed ? 1 : 0;
        });
        auto exitCode = run.get_future();
        std::jthread(std::move(run)).join();
        if (exitCode.get() != 0)
            failures.push_back("The engine run failed.");
        if (captures.size() != 3)
            failures.push_back("Not every frame was read back.");
        for (const Capture &capture : captures)
        {
            const RgbaImage &image = capture.image.get();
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
                failures.push_back("The image " + std::string(capture.what) + " is drawn in another colour:" + drawn);
        }
    }
    catch (const std::exception &error)
    {
        failures.push_back(error.what());
    }
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    for (const auto &failure : failures)
        std::cerr << "Image slot reuse test: " << failure << '\n';
    std::cout << (failures.empty() ? "Image slot reuse tests passed.\n" : "Image slot reuse tests failed.\n");
    return failures.empty() ? 0 : 1;
}

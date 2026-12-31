#include "ImageLoadingTests.h"
#include "PhantomCore.h"
#include "TestPng.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
#include <optional>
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
    constexpr std::uint32_t LostSide = 32;
    // The side of the file whose steps share a read, large enough to be read smaller.
    constexpr std::uint32_t LargeSide = 512;
    constexpr ImageFit SmallFit{Extent, Extent};
    // A step between SmallFit's and the file's own size.
    constexpr ImageFit MiddleFit{LargeSide / 2, LargeSide / 2};
    // A file whose read keeps the worker busy while the steps that must come before the next read run.
    constexpr std::uint32_t BlockerSide = 2048;
    // Files read at once: more than one frame's share of uploads.
    constexpr std::size_t ManyFiles = 512;
    // The worker has read them all after this long, with nothing uploaded meanwhile.
    constexpr std::chrono::milliseconds ManyReadTime{1500};
    constexpr std::size_t KeptImages = 32;
    constexpr std::uint64_t KeptBytes = 2'000'000;
    constexpr std::size_t ChurnFiles = 96;
    constexpr unsigned ChurnFrames = 240, ChurnPerFrame = 12, ChurnCheckEvery = 40;
    // Frames a released slot may wait for the frame ring, with room to spare.
    constexpr std::size_t RingFrames = 8;
    constexpr std::size_t SlotsPerBlock = 64;
    constexpr std::size_t LeftAtShutdown = 64;
    constexpr unsigned RingMargin = 5;
    constexpr int ColourTolerance = 2;
    constexpr double TimeLimitSeconds = 240;
    constexpr Rgba Red{220, 20, 30, 255}, Green{20, 200, 40, 255}, Blue{30, 40, 210, 255}, Grey{120, 120, 120, 255};
    constexpr Rgba Black{0, 0, 0, 255};
    constexpr std::string_view NotReadRecord = "Visual2D image not read";

    // Files next to each other differ in size and colour, so a read that landed in another image's slot shows.
    [[nodiscard]] constexpr std::uint32_t ChurnSide(const std::size_t file) noexcept
    {
        return Extent - static_cast<std::uint32_t>(file % 7);
    }
    [[nodiscard]] constexpr Rgba ChurnColour(const std::size_t file) noexcept
    {
        return file % 3 == 0 ? Red : file % 3 == 1 ? Green : Blue;
    }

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

    // One step of the scenario per rendered frame, or per Update for the steps that run while nothing is rendered: a
    // step that returns false runs again.
    class LoadingClient final : public IGameClient
    {
    public:
        LoadingClient(std::vector<std::string> &failures, std::filesystem::path directory, std::vector<Capture> &captures,
                      RecordingSink &sink, const std::vector<std::string> &records)
            : failures_(failures), directory_(std::move(directory)), captures_(captures), sink_(sink), records_(records) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = Extent;
            config.windowHeight = Extent;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.clearColor = {0, 0, 0, 1};
            config.renderRateMode = RenderRateMode::Unlimited;
            config.releasedImages = {KeptImages, KeptBytes};
            config.diagnostics.sink = &sink_;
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
            blocker_ = File("blocker.png", BlockerSide, Grey);
            fallback_ = File("fallback.png", Extent, Blue);
            PlanLateImage();
            PlanSharedRead();
            PlanDrawableFirst();
            PlanLeaseEndedBeforeRead();
            PlanFallback();
            PlanLostFile();
            PlanManyAtOnce();
            PlanMinimized();
            PlanChurn();
            PlanLeftAtShutdown();
        }
        bool Update(const UpdateContext &context) override
        {
            if (context.totalSeconds > TimeLimitSeconds)
            {
                failures_.push_back("The scenario took too long at step " + std::to_string(next_) + ".");
                return false;
            }
            if (next_ < steps_.size() && steps_[next_].inUpdate && steps_[next_].run())
                ++next_;
            return next_ < steps_.size();
        }
        void Render(const RenderContext &context) override
        {
            ++frame_;
            capture_.reset();
            if (next_ < steps_.size() && !steps_[next_].inUpdate && steps_[next_].run())
                ++next_;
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
                failures_.push_back("A draw named an image the renderer does not have.");
            sprite_ = nullptr;
            lease_.Reset();
            small_.Reset();
            busy_.Reset();
            held_.clear();
            churnHeld_.clear();
            screen_.Shutdown();
        }

    private:
        struct Step
        {
            std::function<bool()> run;
            bool inUpdate{};
        };

        void Do(std::function<void()> step, const bool inUpdate = false)
        {
            steps_.push_back({[step = std::move(step)] {
                                  step();
                                  return true;
                              },
                              inUpdate});
        }
        void Until(std::function<bool()> done, const bool inUpdate = false)
        {
            steps_.push_back({std::move(done), inUpdate});
        }
        void Wait(const unsigned frames)
        {
            for (unsigned frame = 0; frame < frames; ++frame)
                Do([] {});
        }

        // 1. A leased file is not there in the frame that leases it: it has its size and draws nothing. Some frames
        //    later it is ready and drawn.
        void PlanLateImage()
        {
            const auto file = File("late.png", Extent, Red);
            Do([this, file] {
                lease_ = Take(file);
                Expect(IsPending(lease_), "A file image is still being read in the call that leases it.");
                Expect(Width(lease_) == Extent, "Its size is known at once, from the file's header.");
                Show(lease_, "that is still being read", Black);
            });
            Until([this] { return !IsPending(lease_); });
            Do([this] {
                Expect(IsReady(lease_), "A good file becomes ready.");
                Show(lease_, "read on the worker", Red);
            });
            Do([this] { Hide(); });
        }

        // 2. Leases of a file being read share its image, and a smaller step borrows the read on its way: both are
        //    ready with it.
        void PlanSharedRead()
        {
            const auto file = File("shared.png", LargeSide, Grey);
            Do([this, file] {
                lease_ = Take(file);
                const ImageLease again = Take(file);
                small_ = Take(file, SmallFit);
                Expect(again.Get().value == lease_.Get().value && screen_.LeaseCount(lease_.Get()) == 2,
                       "Leases of a file that is being read share its image.");
                Expect(small_.Get().value != lease_.Get().value && Width(small_) == LargeSide,
                       "A smaller step borrows the read that is on its way.");
                Expect(IsPending(lease_) && IsPending(small_), "Both wait for the one read.");
            });
            Until([this] { return !IsPending(lease_); });
            Do([this] {
                Expect(IsReady(lease_) && IsReady(small_), "A step that borrows a read is ready with it.");
                lease_.Reset();
                Show(small_, "borrowed from a read on its way", Grey);
            });
            Do([this] {
                sprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
                small_.Reset();
            });
        }

        // 2b. What can be drawn now comes before a read on its way: a kept image of the step is taken while a larger
        //     step of the file is still being read, and it is not swapped for that read. A read that failed lends
        //     nothing: another step of the file reads it again.
        void PlanDrawableFirst()
        {
            const auto file = File("drawable-first.png", LargeSide, Green);
            Do([this, file] { small_ = Take(file, SmallFit); });
            Until([this] { return !IsPending(small_); });
            Do([this, file] {
                const std::size_t kept = Kept();
                small_.Reset();
                Expect(Kept() == kept + 1, "A read image that is let go is kept.");
                busy_ = Take(blocker_);
                lease_ = Take(file, MiddleFit);
                Expect(IsPending(lease_), "A larger step than the kept one is read.");
                small_ = Take(file, SmallFit);
                Expect(IsReady(small_) && small_.Get().value != lease_.Get().value && Kept() == kept,
                       "A kept image is taken before a read that is still on its way.");
                Show(small_, "kept, while a larger step of its file is being read", Green);
            });
            Until([this] { return !IsPending(lease_) && !IsPending(busy_); });
            Do([this] {
                busy_.Reset();
                Expect(IsReady(lease_) && IsReady(small_), "Both steps are there.");
                sprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
                small_.Reset();
                lease_.Reset();
            });
            Do([this] {
                busy_ = Take(blocker_);
                const auto lost = File("failed-lends-nothing.png", LargeSide, Red);
                lease_ = Take(lost);
                std::filesystem::remove(lost);
            });
            Until([this] { return !IsPending(lease_) && !IsPending(busy_); });
            Do([this] {
                busy_.Reset();
                Expect(Failed(lease_), "The file that went away was not read.");
                const auto again = File("failed-lends-nothing.png", LargeSide, Blue);
                small_ = Take(again, SmallFit);
                Expect(small_ && IsPending(small_), "A read that failed lends nothing: another step reads the file again.");
            });
            Until([this] { return !IsPending(small_); });
            Do([this] {
                Expect(IsReady(small_) && Failed(lease_), "The step read after the failure is there; the failed one stays failed.");
                lease_.Reset();
                Show(small_, "read again after another step of its file failed", Blue);
            });
            Do([this] {
                sprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
                small_.Reset();
            });
        }

        // 3. A lease that ends before its file is read: the image is gone at once, nothing is kept, nothing arrives
        //    later, and the file leased again is read under a new handle.
        void PlanLeaseEndedBeforeRead()
        {
            const auto file = File("dropped.png", Extent, Green);
            Do([this, file] {
                busy_ = Take(blocker_);
                lease_ = Take(file);
                const ImageHandle dropped = lease_.Get();
                const std::size_t kept = Kept();
                lease_.Reset();
                Expect(!rendering_->GetImageSize(dropped), "An image let go before it was read names nothing.");
                Expect(std::holds_alternative<std::string>(rendering_->ImageStatus(dropped)),
                       "A handle the renderer does not have has a reason for a status.");
                Expect(Kept() == kept, "An image without its texture is not kept.");
                lease_ = Take(file);
                Expect(lease_ && lease_.Get().value != dropped.value && IsPending(lease_),
                       "Leased again, it is read again under a new handle.");
            });
            Until([this] { return !IsPending(lease_) && !IsPending(busy_); });
            Do([this] {
                busy_.Reset();
                Show(lease_, "let go before it was read, then leased again", Green);
            });
            Do([this] { Hide(); });
        }

        // 4. A file that cannot be opened takes its fallback's image, and its path stays registered as that image.
        void PlanFallback()
        {
            const auto missing = directory_ / "missing.png";
            Do([this, missing] {
                lease_ = Take(missing, {}, fallback_);
                Expect(lease_ && Width(lease_) == Extent, "A file that cannot be opened takes its fallback's image.");
                const ImageLease again = Take(missing, {}, fallback_);
                const ImageLease registered = screen_.LeaseRegistered(missing);
                Expect(again.Get().value == lease_.Get().value && registered.Get().value == lease_.Get().value,
                       "Its path stays registered as that image.");
                Expect(!screen_.LeaseRegistered(directory_ / "never-leased.png"),
                       "A path that was not leased is not registered.");
                Expect(!Take(directory_ / "missing-2.png", {}, directory_ / "missing-3.png"),
                       "Without a fallback that opens the file gives its reason.");
                Expect(screen_.ImageCount() == 1, "A file that gave its reason is not registered.");
            });
            Until([this] { return !IsPending(lease_); });
            Do([this] {
                Expect(screen_.LeaseCount(lease_.Get()) == 1, "Leases that ended are not counted.");
                Show(lease_, "of the fallback of a missing file", Blue);
            });
            Do([this] {
                Hide();
                Expect(screen_.ImageCount() == 0 && screen_.LiveLeases() == 0, "The last lease to end forgets the path.");
            });
        }

        // 5. A file that goes away after its header was read and before the worker reads it. Without a fallback it
        //    fails later: one record, no draw, no unknown image. With one it shows the fallback's picture.
        void PlanLostFile()
        {
            Do([this] {
                busy_ = Take(blocker_);
                const auto lost = File("lost.png", LostSide, Red);
                lease_ = Take(lost);
                std::filesystem::remove(lost);
                Expect(IsPending(lease_) && Width(lease_) == LostSide, "Its header gave its size.");
                recordsBefore_ = NotReadRecords();
                Show(lease_, "whose file went away", Black);
            });
            Until([this] { return !IsPending(lease_); });
            Do([this] {
                Expect(Failed(lease_), "A file that goes away before it is read fails later, with a reason.");
                Expect(NotReadRecords() == recordsBefore_ + 1 && LastRecordNames("lost.png"),
                       "The engine records an image that was not read once, with its path.");
                Expect(Width(lease_) == LostSide, "It keeps the size its header gave.");
                Show(lease_, "that was not read", Black);
            });
            Do([this] {
                Expect(NotReadRecords() == recordsBefore_ + 1, "Drawing an image that was not read records nothing more.");
                const std::size_t kept = Kept();
                Hide();
                Expect(Kept() == kept, "An image that was not read is not kept.");
                // The worker is busy again before the next file is leased and removed.
                busy_.Reset();
                busy_ = Take(blocker_);
                const auto lost = File("lost-with-fallback.png", LostSide, Red);
                lease_ = Take(lost, {}, fallback_);
                std::filesystem::remove(lost);
                Expect(IsPending(lease_) && Width(lease_) == LostSide, "While it is read it has its own header's size.");
            });
            Until([this] { return !IsPending(lease_) && !IsPending(busy_); });
            Do([this] {
                busy_.Reset();
                Expect(IsReady(lease_) && Width(lease_) == Extent,
                       "A file that goes away before it is read shows its fallback, at the fallback's size.");
                Expect(NotReadRecords() == recordsBefore_ + 1, "A file shown by its fallback is no failure.");
                Show(lease_, "of the fallback of a file lost before its read", Blue);
            });
            Do([this] {
                const std::size_t kept = Kept();
                Hide();
                Expect(Kept() == kept, "A fallback's picture under another path is not kept.");
            });
        }

        // 6. Many files leased in one frame and all read before the next: their uploads are spread over frames, and
        //    FinishImageLoads uploads whatever is left at once.
        void PlanManyAtOnce()
        {
            for (std::size_t i = 0; i < ManyFiles; ++i)
                many_.push_back(File("many-" + std::to_string(i) + ".png", Extent, ChurnColour(i)));
            Do([this] {
                for (const auto &file : many_)
                    held_.push_back(Take(file));
                Expect(Ready(held_) == 0, "Nothing is read in the frame that leases it.");
                // No frame runs meanwhile, so nothing is uploaded before every file is read.
                std::this_thread::sleep_for(ManyReadTime);
            });
            Do([this] {
                const std::size_t ready = Ready(held_);
                Expect(ready > 0 && ready < ManyFiles,
                       "One frame uploads a share of the files that were read: " + std::to_string(ready));
                mostInOneFrame_ = ready;
                readyBefore_ = ready;
                manyFrames_ = 1;
            });
            Until([this] {
                const std::size_t ready = Ready(held_);
                if (ready == readyBefore_)
                    return ready == ManyFiles;
                ++manyFrames_;
                mostInOneFrame_ = std::max(mostInOneFrame_, ready - readyBefore_);
                readyBefore_ = ready;
                return ready == ManyFiles;
            });
            Do([this] {
                std::cout << "Image loading: " << ManyFiles << " files uploaded over " << manyFrames_ << " frames, at most "
                          << mostInOneFrame_ << " in one\n";
                Show(held_.back(), "one of many read at once", ChurnColour(ManyFiles - 1));
            });
            Do([this] {
                sprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
                held_.clear();
            });
            Wait(RingMargin);
            Do([this] {
                for (const auto &file : many_)
                    held_.push_back(Take(file));
                rendering_->FinishImageLoads();
                Expect(Ready(held_) == ManyFiles, "FinishImageLoads reads and uploads every image that is still on its way.");
                held_.clear();
            });
            Wait(RingMargin);
        }

        // 7. Minimized, no frame is rendered: a file leased then is still read and uploaded.
        void PlanMinimized()
        {
            const auto file = File("minimized.png", Extent, Green);
            Do([this] {
                ShowEngineWindow(SW_SHOWMINNOACTIVE);
                stoppedFrame_ = frame_;
            }, true);
            Do([this, file] {
                lease_ = Take(file);
                Expect(IsPending(lease_), "A file leased while nothing is rendered is read on the worker as well.");
            }, true);
            Until([this] { return !IsPending(lease_); }, true);
            Do([this] {
                Expect(IsReady(lease_), "It becomes ready without a frame.");
                Expect(frame_ == stoppedFrame_, "A minimized window must not render.");
                ShowEngineWindow(SW_SHOWNOACTIVATE);
            }, true);
            Do([this] { Show(lease_, "read while nothing was rendered", Green); });
            Do([this] { Hide(); });
        }

        // 8. Churn: files leased and let go in a changing order, most before they are read. Every image that stays
        //    has its own file's size, the last one shown its own colour, and the descriptor blocks stay bounded.
        void PlanChurn()
        {
            for (std::size_t i = 0; i < ChurnFiles; ++i)
                churn_.push_back(File("churn-" + std::to_string(i) + ".png", ChurnSide(i), ChurnColour(i)));
            Do([this] {
                churnHeld_.resize(ChurnFiles);
                churnBlocks_ = Blocks();
            });
            for (unsigned frame = 0; frame < ChurnFrames; ++frame)
                Do([this, frame] {
                    for (unsigned i = 0; i < ChurnPerFrame; ++i)
                    {
                        random_ = random_ * 1'664'525U + 1'013'904'223U;
                        const std::size_t file = (random_ >> 12) % ChurnFiles;
                        if (churnHeld_[file])
                            churnHeld_[file].Reset();
                        else
                            churnHeld_[file] = Take(churn_[file]);
                        ++(churnHeld_[file] ? churnLeases_ : churnEnds_);
                    }
                    if ((frame + 1) % ChurnCheckEvery == 0)
                        CheckChurn();
                });
            Do([this] {
                std::size_t shown = 0;
                while (shown < ChurnFiles && !churnHeld_[shown])
                    ++shown;
                if (shown == ChurnFiles)
                {
                    churnHeld_[0] = Take(churn_[0]);
                    rendering_->FinishImageLoads();
                    shown = 0;
                }
                Show(churnHeld_[shown], "left by the churn", ChurnColour(shown));
            });
            Do([this] {
                sprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
                churnHeld_.clear();
                Expect(screen_.ImageCount() == 0 && screen_.LiveLeases() == 0, "Churn must leave nothing registered.");
                // Held, kept and waiting for the frame ring at once, at most.
                const std::size_t slots = ChurnFiles + KeptImages + ChurnPerFrame * RingFrames;
                const std::uint32_t most = churnBlocks_ + static_cast<std::uint32_t>(slots / SlotsPerBlock + 1);
                Expect(Blocks() <= most, "Churn keeps taking descriptor blocks: " + std::to_string(churnBlocks_) +
                                             " then " + std::to_string(Blocks()));
                std::cout << "Image loading churn: " << churnLeases_ << " leases, " << churnEnds_ << " ended, "
                          << Blocks() - churnBlocks_ << " more blocks\n";
            });
            Wait(RingMargin);
        }
        void CheckChurn()
        {
            rendering_->FinishImageLoads();
            for (std::size_t file = 0; file < ChurnFiles; ++file)
            {
                if (!churnHeld_[file])
                    continue;
                Expect(IsReady(churnHeld_[file]), "Churn left an image that was not read.");
                Expect(Width(churnHeld_[file]) == ChurnSide(file), "Churn gave an image another file's picture.");
            }
        }

        // 9. Reads that nobody took or released when the engine shuts down: the renderer drops them.
        void PlanLeftAtShutdown()
        {
            Do([this] {
                static_cast<void>(rendering_->LoadImageFile(blocker_));
                for (std::size_t i = 0; i < LeftAtShutdown; ++i)
                    static_cast<void>(rendering_->LoadImageFile(many_[i]));
            });
        }

        [[nodiscard]] std::filesystem::path File(const std::string &name, const std::uint32_t side, const Rgba colour)
        {
            const auto path = directory_ / name;
            WriteSolid(path, side, colour);
            return path;
        }
        // A lease as a game takes it; empty when the file gives a reason.
        [[nodiscard]] ImageLease Take(const std::filesystem::path &path, const ImageFit fit = {},
                                      const std::filesystem::path &fallback = {})
        {
            auto leased = screen_.TryLeaseImage(path, fit, fallback);
            auto *const lease = std::get_if<ImageLease>(&leased);
            return lease != nullptr ? std::move(*lease) : ImageLease{};
        }
        [[nodiscard]] bool IsPending(const ImageLease &lease) const
        {
            return screen_.GetImageStatus(lease.Get()) == ImagePreparationStatus{ImagePreparation::Pending};
        }
        [[nodiscard]] bool IsReady(const ImageLease &lease) const
        {
            return screen_.GetImageStatus(lease.Get()) == ImagePreparationStatus{ImagePreparation::Ready};
        }
        [[nodiscard]] bool Failed(const ImageLease &lease) const
        {
            return std::holds_alternative<std::string>(screen_.GetImageStatus(lease.Get()));
        }
        [[nodiscard]] std::size_t Ready(const std::vector<ImageLease> &leases) const
        {
            return static_cast<std::size_t>(
                std::ranges::count_if(leases, [this](const ImageLease &lease) { return IsReady(lease); }));
        }
        [[nodiscard]] std::size_t NotReadRecords() const
        {
            return static_cast<std::size_t>(std::ranges::count_if(
                records_, [](const std::string &record) { return record.find(NotReadRecord) != std::string::npos; }));
        }
        [[nodiscard]] bool LastRecordNames(const std::string_view file) const
        {
            const auto last = std::ranges::find_if(records_.rbegin(), records_.rend(), [](const std::string &record) {
                return record.find(NotReadRecord) != std::string::npos;
            });
            return last != records_.rend() && last->find(file) != std::string::npos;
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
        [[nodiscard]] std::uint32_t Width(const ImageLease &lease) const
        {
            const auto size = rendering_->GetImageSize(lease.Get());
            return size ? static_cast<std::uint32_t>(size->width) : 0;
        }
        [[nodiscard]] std::size_t Kept() const { return rendering_->ReleasedImages().images; }
        [[nodiscard]] std::uint32_t Blocks() const { return textures_->DescriptorUsage().blocksInUse; }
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
        void Expect(const bool condition, const std::string &failure)
        {
            if (!condition)
                failures_.push_back(failure);
        }

        std::vector<std::string> &failures_;
        std::filesystem::path directory_;
        std::vector<Capture> &captures_;
        RecordingSink &sink_;
        const std::vector<std::string> &records_;
        Visual2DRenderSystem *rendering_{};
        TextureManager *textures_{};
        std::vector<Step> steps_;
        std::size_t next_{};
        std::uint64_t frame_{}, stoppedFrame_{};
        // What this frame shows, when it is to be read back.
        std::optional<std::pair<std::string_view, Rgba>> capture_;
        std::filesystem::path blocker_, fallback_;
        std::vector<std::filesystem::path> many_, churn_;
        std::size_t recordsBefore_{}, readyBefore_{}, mostInOneFrame_{}, manyFrames_{};
        std::uint32_t random_{1};
        std::uint32_t churnBlocks_{};
        std::size_t churnLeases_{}, churnEnds_{};
        ScreenVisual2DManager screen_;
        // Declared before the Canvas, whose sprite draws the leased images: the Canvas goes first.
        std::vector<ImageLease> held_, churnHeld_;
        ImageLease lease_, small_, busy_;
        Visual2DCanvas canvas_{{Extent, Extent}};
        Visual2DNode *sprite_{};
    };

    void Run(std::vector<std::string> &failures, const std::filesystem::path &directory)
    {
        std::vector<Capture> captures;
        std::vector<std::string> records;
        RecordingSink sink(records);
        std::packaged_task<int()> run([&] {
            GraphicsDiagnostics diagnostics;
            const int result = RunWithGraphicsDiagnostics(
                std::make_unique<LoadingClient>(failures, directory, captures, sink, records), diagnostics);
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
                failures.push_back("The image " + std::string(capture.what) + " is drawn in another colour:" + drawn + ".");
        }
    }
} // namespace

int TestImageLoading()
{
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory =
        std::filesystem::temp_directory_path() / ("phantomcore-image-loading-" + std::to_string(nonce));
    std::vector<std::string> failures;
    try
    {
        std::filesystem::create_directories(directory);
        Run(failures, directory);
    }
    catch (const std::exception &error)
    {
        failures.push_back(error.what());
    }
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    for (const auto &failure : failures)
        std::cerr << "Image loading test: " << failure << '\n';
    std::cout << (failures.empty() ? "Image loading tests passed.\n" : "Image loading tests failed.\n");
    return failures.empty() ? 0 : 1;
}

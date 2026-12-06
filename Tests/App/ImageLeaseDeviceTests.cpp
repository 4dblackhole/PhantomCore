#include "ImageLeaseDeviceTests.h"
#include "PhantomCore.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <string>
#include <thread>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr std::uint32_t Extent = 64;
    // More distinct files than the texture descriptor heap holds at once (64 blocks of 64).
    constexpr std::size_t PathCount = 4'200;
    // Frames well past the frame ring (FrameCount + 1 render indices) between the steps that wait for it.
    constexpr unsigned RingMargin = 5;
    constexpr unsigned FillFrame = 2;
    constexpr unsigned ReleaseFrame = FillFrame + 1;
    constexpr unsigned RefillFrame = ReleaseFrame + RingMargin;
    constexpr unsigned CycleStartFrame = RefillFrame + 1;
    // 10,000 lease/release cycles in all, spread so the slots each frame retires come back after the ring.
    constexpr unsigned CycleFrames = 100;
    constexpr unsigned CyclesPerFrame = 100;
    constexpr unsigned CycleEndFrame = CycleStartFrame + CycleFrames;
    constexpr unsigned CheckFrame = CycleEndFrame + RingMargin;
    // A sprite left naming a released image (a lifetime bug) is counted from here.
    constexpr unsigned StaleFrame = CheckFrame + 1;
    constexpr unsigned Frames = StaleFrame + 4;

    // A 24-bit bottom-up BMP of one colour, one row.
    void WriteBitmap(const std::filesystem::path &path, const std::uint32_t width)
    {
        const std::uint32_t stride = (width * 3 + 3) & ~3U;
        const std::uint32_t size = 54 + stride;
        std::vector<std::uint8_t> bytes(size, 0);
        const auto put32 = [&bytes](std::size_t at, std::uint32_t value) {
            for (int i = 0; i < 4; ++i)
                bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
        };
        bytes[0] = 'B';
        bytes[1] = 'M';
        put32(2, size);
        put32(10, 54);
        put32(14, 40);
        put32(18, width);
        put32(22, 1);
        bytes[26] = 1;
        bytes[28] = 24;
        for (std::uint32_t x = 0; x < width * 3; ++x)
            bytes[54 + x] = 200;
        std::ofstream file(path, std::ios::binary);
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    // 1. Leases distinct files (each twice: one image, two leases) until the heap is full, with a sprite drawing one.
    // 2. Takes the image off the sprite, ends every lease: nothing is registered. After the ring the heap fills to
    //    the same count again.
    // 3. 10,000 cycles of two leases of one file ending: every cycle shares one image and leaves nothing behind.
    // 4. No draw named a released image; then a sprite left on a released image is counted.
    class LeaseClient final : public IGameClient
    {
    public:
        LeaseClient(std::vector<std::string> &failures, std::filesystem::path directory,
                    std::array<std::size_t, 2> &filled)
            : failures_(failures), directory_(std::move(directory)), filled_(filled) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = Extent;
            config.windowHeight = Extent;
            config.autoExitAfterRenderedFrames = Frames;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            rendering_ = &services.visual2DRendering;
            screen_.Initialize(*rendering_, {static_cast<float>(Extent), static_cast<float>(Extent)});
            for (std::size_t i = 0; i < PathCount; ++i)
            {
                paths_.push_back(directory_ / ("lease-" + std::to_string(i) + ".bmp"));
                WriteBitmap(paths_.back(), 1 + static_cast<std::uint32_t>(i % 3));
            }
            sprite_ = &CreateSprite(canvas_.Root(), {-32, -32, 64, 64}, {});
        }
        bool Update(const UpdateContext &) override { return true; }
        void Render(const RenderContext &context) override
        {
            ++frame_;
            if (frame_ == FillFrame)
                filled_[0] = Fill();
            if (frame_ == ReleaseFrame)
                ReleaseAll();
            if (frame_ == RefillFrame)
            {
                filled_[1] = Fill();
                ReleaseAll();
            }
            if (frame_ > CycleStartFrame && frame_ <= CycleEndFrame)
                Cycle();
            if (frame_ == CheckFrame)
                CheckClean();
            if (frame_ == StaleFrame)
                LeaveStaleSprite();
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas_, context, {}, 0);
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            if (rendering_ != nullptr && rendering_->UnknownImageDraws() == unknownBeforeStale_)
                failures_.push_back("A sprite drawing a released image must be counted.");
            sprite_ = nullptr;
            leases_.clear();
            screen_.Shutdown();
        }

    private:
        // Leases paths in order until one is refused; returns how many images were held.
        std::size_t Fill()
        {
            for (const auto &path : paths_)
            {
                try
                {
                    auto first = screen_.TryLeaseImage(path);
                    if (!std::holds_alternative<ImageLease>(first))
                        break;
                    auto second = screen_.LeaseImage(path);
                    ImageLease &held = std::get<ImageLease>(first);
                    if (second.Get().value != held.Get().value || screen_.LeaseCount(held.Get()) != 2)
                        failures_.push_back("Two leases of one file must share one image.");
                    leases_.push_back(std::move(held));
                    leases_.push_back(std::move(second));
                }
                catch (const std::exception &)
                {
                    break;
                }
            }
            if (leases_.empty())
                failures_.push_back("No image was leased.");
            else
                sprite_->GetComponent<SpriteVisualComponent>()->SetImage(leases_.front().Get());
            if (screen_.ImageCount() * 2 != leases_.size())
                failures_.push_back("Every leased file must be one registered image.");
            return screen_.ImageCount();
        }

        void ReleaseAll()
        {
            // The sprite lets go of its image before the lease ends.
            sprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
            const ImageHandle drawn = leases_.empty() ? ImageHandle{} : leases_.front().Get();
            leases_.clear();
            if (screen_.ImageCount() != 0 || screen_.LiveLeases() != 0)
                failures_.push_back("Ending every lease must leave nothing registered.");
            if (rendering_->GetImageSize(drawn))
                failures_.push_back("An image whose leases all ended must be released.");
        }

        void Cycle()
        {
            for (unsigned cycle = 0; cycle < CyclesPerFrame; ++cycle)
            {
                const auto &path = paths_[(static_cast<std::size_t>(frame_) * CyclesPerFrame + cycle) % paths_.size()];
                ImageLease first = screen_.LeaseImage(path);
                ImageLease second = screen_.LeaseImage(path);
                sprite_->GetComponent<SpriteVisualComponent>()->SetImage(first.Get());
                if (first.Get().value != second.Get().value)
                    failures_.push_back("Every cycle must share one image.");
                sprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
                ++cycles_;
            }
        }

        void CheckClean()
        {
            if (cycles_ != CycleFrames * CyclesPerFrame)
                failures_.push_back("Not every lease cycle ran.");
            if (screen_.ImageCount() != 0 || screen_.LiveLeases() != 0)
                failures_.push_back("Lease cycles must leave nothing registered.");
            if (rendering_->UnknownImageDraws() != 0)
                failures_.push_back("A draw named a released image: " + std::to_string(rendering_->UnknownImageDraws()));
        }

        void LeaveStaleSprite()
        {
            unknownBeforeStale_ = rendering_->UnknownImageDraws();
            ImageLease lease = screen_.LeaseImage(paths_.front());
            sprite_->GetComponent<SpriteVisualComponent>()->SetImage(lease.Get());
            // The lease ends here while the sprite still names its image: a lifetime bug the counter shows.
        }

        std::vector<std::string> &failures_;
        std::filesystem::path directory_;
        std::array<std::size_t, 2> &filled_;
        Visual2DRenderSystem *rendering_{};
        // Declared before the Canvas, whose sprite draws the leased images: the Canvas goes first.
        std::vector<ImageLease> leases_;
        ScreenVisual2DManager screen_;
        Visual2DCanvas canvas_{{Extent, Extent}};
        Visual2DNode *sprite_{};
        std::vector<std::filesystem::path> paths_;
        unsigned frame_{};
        std::size_t cycles_{};
        std::uint64_t unknownBeforeStale_{};
    };
} // namespace

int TestImageLeaseDevice()
{
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory = std::filesystem::temp_directory_path() / ("phantomcore-image-leases-" + std::to_string(nonce));
    std::vector<std::string> failures;
    try
    {
        std::filesystem::create_directories(directory);
        std::array<std::size_t, 2> filled{};
        std::packaged_task<int()> run([&] {
            GraphicsDiagnostics diagnostics;
            const int result =
                RunWithGraphicsDiagnostics(std::make_unique<LeaseClient>(failures, directory, filled), diagnostics);
            for (const auto &message : diagnostics.messages)
                failures.push_back("GPU: " + message.description);
            return result != 0 || diagnostics.status == GraphicsDiagnostics::Status::ReadFailed ? 1 : 0;
        });
        auto exitCode = run.get_future();
        std::jthread(std::move(run)).join();
        if (exitCode.get() != 0)
            failures.push_back("The engine run failed.");
        if (filled[0] == 0 || filled[0] != filled[1])
            failures.push_back("Refilling after every lease ended must hold as many images: " +
                               std::to_string(filled[0]) + " then " + std::to_string(filled[1]));
        std::cout << "Leased images held at once before the heap was full: " << filled[0] << '\n';
    }
    catch (const std::exception &error)
    {
        failures.push_back(error.what());
    }
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    for (const auto &failure : failures)
        std::cerr << "Image lease device test: " << failure << '\n';
    std::cout << (failures.empty() ? "Image lease device tests passed.\n" : "Image lease device tests failed.\n");
    return failures.empty() ? 0 : 1;
}

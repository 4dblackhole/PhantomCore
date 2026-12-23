#include "ImageLeaseTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    // A lease is the only owner of its count: copying one would release the image twice.
    static_assert(!std::is_copy_constructible_v<ImageLease> && !std::is_copy_assignable_v<ImageLease>);
    static_assert(!std::is_copy_constructible_v<ImageAliasLease> && !std::is_copy_assignable_v<ImageAliasLease>);
    static_assert(std::is_nothrow_move_constructible_v<ImageLease> && std::is_nothrow_move_assignable_v<ImageLease>);

    // Every file read is a new image; records reads and releases.
    class CountingRenderer final : public Visual2DRenderSystem
    {
    public:
        std::map<std::filesystem::path, int> reads;
        std::vector<std::uint64_t> released;
        std::size_t pixels{};

        std::variant<ImageHandle, std::string> LoadImageFile(const std::filesystem::path& path, ImageFit) override
        {
            if (path.filename() == L"missing.png")
                return std::string("missing.png does not exist.");
            ++reads[path];
            const ImageHandle image{++next_};
            live_.push_back(image.value);
            return image;
        }
        std::variant<ImageHandle, std::string> CreatePixelImage(std::uint32_t, std::uint32_t,
                                                                std::span<const std::uint8_t>) override
        {
            ++pixels;
            const ImageHandle image{++next_};
            live_.push_back(image.value);
            return image;
        }
        std::optional<Size> GetImageSize(const ImageHandle image) const noexcept override
        {
            return Live(image) ? std::optional{Size{4, 4}} : std::nullopt;
        }
        void ReleaseImage(const ImageHandle image) noexcept override
        {
            if (!Live(image))
                return;
            std::erase(live_, image.value);
            released.push_back(image.value);
        }
        [[nodiscard]] bool Live(const ImageHandle image) const noexcept
        {
            return std::find(live_.begin(), live_.end(), image.value) != live_.end();
        }
        [[nodiscard]] std::size_t LiveCount() const noexcept { return live_.size(); }
        void SubmitScreen(const Visual2DCanvas&, const RenderContext&, Point, std::uint32_t) override {}
        void SubmitPlane(const Visual2DCanvas&, const RenderContext&, const Float4x4&, Size, const Float4x4&) override {}
        std::variant<RenderTargetTextureHandle, std::string> CreateCanvasRenderTarget(std::uint32_t,
                                                                                      std::uint32_t) override
        {
            return {};
        }
        void RenderToTexture(const Visual2DCanvas&, const RenderTargetTextureHandle&, const RenderContext&) override {}

    private:
        std::uint64_t next_{};
        std::vector<std::uint64_t> live_;
    };

    [[nodiscard]] ImageLease Lease(ScreenVisual2DManager& visuals, const std::filesystem::path& path, ImageFit fit = {})
    {
        std::variant<ImageLease, std::string> leased = visuals.TryLeaseImage(path, fit);
        return std::holds_alternative<ImageLease>(leased) ? std::get<ImageLease>(std::move(leased)) : ImageLease{};
    }

    void TestCounts()
    {
        CountingRenderer renderer;
        ScreenVisual2DManager visuals;
        visuals.Initialize(renderer, {1280, 720});
        ImageLease first = Lease(visuals, L"a.png");
        ImageLease second = Lease(visuals, L"a.png");
        Check(first && first.Get().value == second.Get().value, "Two leases of one path and step share one image.");
        Check(renderer.reads[L"a.png"] == 1 && visuals.LeaseCount(first.Get()) == 2, "The file is read once, leased twice.");
        const ImageHandle image = first.Get();
        first.Reset();
        Check(!first && renderer.released.empty() && renderer.Live(image), "The image stays while a lease lives.");
        second.Reset();
        Check(renderer.released == std::vector<std::uint64_t>{image.value}, "The last lease releases the image once.");
        Check(visuals.LeaseCount(image) == 0 && visuals.ImageCount() == 0, "The registry forgets the released image.");
        second.Reset();
        Check(renderer.released.size() == 1, "Resetting an empty lease does nothing.");
        ImageLease again = Lease(visuals, L"a.png");
        Check(renderer.reads[L"a.png"] == 2 && again.Get().value != image.value, "A released path reads its file again.");
        // Another fit step is another image with its own count.
        ImageLease small = Lease(visuals, L"a.png", {100, 100});
        Check(small.Get().value != again.Get().value && visuals.LeaseCount(small.Get()) == 1, "Each step counts apart.");
        // A file that does not decode leases nothing.
        Check(std::holds_alternative<std::string>(visuals.TryLeaseImage(L"missing.png")), "A missing file gives its reason.");
        Check(visuals.LiveLeases() == 2, "Only the live leases count.");
        visuals.Shutdown();
    }

    void TestMoves()
    {
        CountingRenderer renderer;
        ScreenVisual2DManager visuals;
        visuals.Initialize(renderer, {1280, 720});
        ImageLease lease = Lease(visuals, L"b.png");
        const ImageHandle image = lease.Get();
        ImageLease moved(std::move(lease));
        // The moved-from state is what this test checks.
#pragma warning(suppress : 26800)
        Check(!lease && moved.Get().value == image.value && visuals.LeaseCount(image) == 1, "A move hands the count over.");
        lease.Reset();
        Check(renderer.released.empty(), "A moved-from lease releases nothing.");
        ImageLease assigned = Lease(visuals, L"c.png");
        const ImageHandle replaced = assigned.Get();
        assigned = std::move(moved);
        Check(assigned.Get().value == image.value && renderer.released == std::vector<std::uint64_t>{replaced.value},
              "Move assignment ends the lease it replaces.");
        ImageLease& same = assigned;
        assigned = std::move(same);
        // A self-move leaves the lease as it was, which this test checks.
#pragma warning(suppress : 26800)
        Check(assigned.Get().value == image.value && visuals.LeaseCount(image) == 1, "Self-move keeps the lease.");
        {
            const ImageLease scoped = Lease(visuals, L"d.png");
            Check(renderer.Live(scoped.Get()), "A scoped lease holds its image.");
        }
        Check(renderer.released.size() == 2, "A lease going out of scope releases its image.");
        visuals.Shutdown();
    }

    void TestAliasesAndPixels()
    {
        CountingRenderer renderer;
        ScreenVisual2DManager visuals;
        visuals.Initialize(renderer, {1280, 720});
        constexpr std::array<std::uint8_t, 4> transparent{};
        std::variant<ImageLease, std::string> made = visuals.LeasePixelImage(1, 1, transparent);
        ImageLease pixel = std::holds_alternative<ImageLease>(made) ? std::get<ImageLease>(std::move(made)) : ImageLease{};
        Check(pixel && renderer.pixels == 1 && visuals.LeaseCount(pixel.Get()) == 1, "A pixel image is leased once.");
        ImageAliasLease alias = visuals.LeaseAlias(L"skin/broken.png", pixel);
        Check(alias && visuals.LeaseCount(pixel.Get()) == 2, "An alias leases its target.");
        ImageLease viaPath = Lease(visuals, L"skin/broken.png", {64, 64});
        Check(viaPath.Get().value == pixel.Get().value && renderer.reads.empty(), "The aliased path is never opened.");
        Check(!visuals.LeaseAlias(L"skin/broken.png", pixel), "A path aliased already keeps its alias.");
        ImageLease file = Lease(visuals, L"skin/real.png");
        Check(!visuals.LeaseAlias(L"skin/real.png", pixel), "A registered path keeps its own image.");
        const ImageHandle target = pixel.Get();
        pixel.Reset();
        viaPath.Reset();
        Check(renderer.Live(target), "The alias keeps its target alive.");
        alias.Reset();
        Check(!renderer.Live(target), "The alias's end releases a target nobody else leases.");
        ImageLease reopened = Lease(visuals, L"skin/broken.png");
        Check(renderer.reads[L"skin/broken.png"] == 1, "After the alias ends the path opens its own file.");
        // An alias needs a live lease of this manager.
        ImageLease ended = Lease(visuals, L"skin/ended.png");
        ImageLease moved = std::move(ended);
        Check(!visuals.LeaseAlias(L"skin/x.png", ImageLease{}), "An empty lease is no alias target.");
        ScreenVisual2DManager other;
        other.Initialize(renderer, {1280, 720});
        Check(!other.LeaseAlias(L"skin/x.png", moved), "Another manager's lease is no alias target.");
        other.Shutdown();
        visuals.Shutdown();
    }

    // An alias target must be a lease of this manager's current run: a lease kept from before a Shutdown names a
    // handle the new run may hand out again for another image.
    void TestAliasOfEarlierRun()
    {
        CountingRenderer renderer;
        ScreenVisual2DManager visuals;
        visuals.Initialize(renderer, {1280, 720});
        ImageLease old = Lease(visuals, L"old.png");
        visuals.Shutdown();
        CountingRenderer restarted;
        visuals.Initialize(restarted, {1280, 720});
        ImageLease fresh = Lease(visuals, L"fresh.png");
        Check(fresh.Get().value == old.Get().value, "The new run hands out the old lease's handle value again.");
        // Kept while the count is checked: a refused alias that still held a reference would hold it only while it lives.
        const ImageAliasLease refused = visuals.LeaseAlias(L"skin/x.png", old);
        Check(!refused, "A lease of an earlier run is no alias target.");
        Check(visuals.LeaseCount(fresh.Get()) == 1, "The refused alias counts nothing on the new run's image.");
        ImageLease x = Lease(visuals, L"skin/x.png");
        Check(x.Get().value != fresh.Get().value && restarted.reads[L"skin/x.png"] == 1,
              "The path of a refused alias opens its own file.");
        old.Reset();
        Check(restarted.Live(fresh.Get()) && visuals.LeaseCount(fresh.Get()) == 1, "Ending the old lease touches nothing.");
        x.Reset();
        fresh.Reset();
        visuals.Shutdown();
    }

    // The leases left at shutdown are the run's report: the destructor's Shutdown of a manager that is no longer
    // running keeps it, and so does a second Shutdown.
    void TestShutdownReportKept()
    {
        CountingRenderer renderer;
        ScreenVisual2DManager visuals;
        visuals.Initialize(renderer, {1280, 720});
        ImageLease kept = Lease(visuals, L"k.png");
        visuals.Shutdown();
        visuals.Shutdown();
        Check(visuals.LeasesLeftAtShutdown() == 1, "A second Shutdown keeps the run's report.");
        kept.Reset();
        Check(visuals.LeasesLeftAtShutdown() == 1 && renderer.released.empty(), "The late lease end changes nothing.");
    }

    void TestShutdownWithLiveLeases()
    {
        CountingRenderer renderer;
        auto visuals = std::make_unique<ScreenVisual2DManager>();
        visuals->Initialize(renderer, {1280, 720});
        ImageLease kept = Lease(*visuals, L"f.png");
        constexpr std::array<std::uint8_t, 4> pixel{};
        std::variant<ImageLease, std::string> made = visuals->LeasePixelImage(1, 1, pixel);
        ImageLease keptPixel = std::get<ImageLease>(std::move(made));
        ImageAliasLease alias = visuals->LeaseAlias(L"g.png", keptPixel);
        Check(visuals->LiveLeases() == 3, "Three leases live before shutdown.");
        visuals->Shutdown();
        Check(visuals->LeasesLeftAtShutdown() == 3, "Shutdown reports the leases still live.");
        // A new run on a new renderer hands out handle 1 again; the old leases must not touch it.
        CountingRenderer restarted;
        visuals->Initialize(restarted, {1280, 720});
        ImageLease fresh = Lease(*visuals, L"n.png");
        Check(fresh.Get().value == kept.Get().value, "The new run reuses the old lease's handle value.");
        kept.Reset();
        keptPixel.Reset();
        alias.Reset();
        Check(renderer.released.empty() && restarted.released.empty(), "Leases of an earlier run release nothing.");
        Check(restarted.Live(fresh.Get()) && visuals->LeaseCount(fresh.Get()) == 1 && visuals->LiveLeases() == 1,
              "The new run's image keeps its own count.");
        fresh.Reset();
        visuals->Shutdown();
        Check(visuals->LeasesLeftAtShutdown() == 0, "A run whose leases all ended leaves none.");
    }

    void TestManyCycles()
    {
        CountingRenderer renderer;
        ScreenVisual2DManager visuals;
        visuals.Initialize(renderer, {1280, 720});
        constexpr int Cycles = 10'000;
        for (int cycle = 0; cycle < Cycles; ++cycle)
        {
            ImageLease first = Lease(visuals, L"h.png");
            ImageLease second = Lease(visuals, L"h.png");
            Check(first.Get().value == second.Get().value, "Every cycle shares one image.");
        }
        Check(renderer.reads[L"h.png"] == Cycles && renderer.released.size() == static_cast<std::size_t>(Cycles),
              "Each cycle reads and releases the image once.");
        Check(renderer.LiveCount() == 0 && visuals.ImageCount() == 0 && visuals.LiveLeases() == 0,
              "Lease cycles leave nothing behind.");
        visuals.Shutdown();
    }
} // namespace

namespace
{
    // Two managers over one registry: an image both show is read once and released with its last lease of either.
    void TestSharedRegistry()
    {
        CountingRenderer renderer;
        ScreenVisual2DManager window;
        window.Initialize(renderer, {1280, 720});
        const auto lease = [](ScreenVisual2DManager& manager, const wchar_t* const path) {
            auto found = manager.TryLeaseImage(path);
            Check(std::holds_alternative<ImageLease>(found), "A shared registry leases a readable file.");
            return std::move(std::get<ImageLease>(found));
        };
        ImageLease shown = lease(window, L"a.png");
        {
            ScreenVisual2DManager offscreen;
            offscreen.Initialize(window, {640, 360});
            const ScreenCanvasHandle canvas = offscreen.CreateOwnedCanvas();
            Check(window.CanvasCount() == 0 && offscreen.CanvasCount() == 1, "Each manager has its own Canvases.");
            const ImageLease same = lease(offscreen, L"a.png"), own = lease(offscreen, L"b.png");
            Check(same.Get().value == shown.Get().value && renderer.reads[L"a.png"] == 1, "A shared image is read once.");
            Check(window.LeaseCount(shown.Get()) == 2, "Both managers count in one registry.");
            const ImageAliasLease alias = offscreen.LeaseAlias(L"c.png", own);
            Check(static_cast<bool>(alias) && lease(window, L"c.png").Get().value == own.Get().value,
                  "An alias made through one answers in both.");
        }
        Check(renderer.released.size() == 1, "The second set of screens releases only what it alone showed.");
        Check(window.LeaseCount(shown.Get()) == 1, "The window's image stays when the other screens end.");
        shown.Reset();
        Check(renderer.released.size() == 2, "The last lease releases the shared image.");
        window.Shutdown();
        Check(window.LeasesLeftAtShutdown() == 0, "No lease is left behind.");
    }
}

int TestImageLeases()
{
    failureCount = 0;
    TestCounts();
    TestMoves();
    TestAliasesAndPixels();
    TestAliasOfEarlierRun();
    TestShutdownReportKept();
    TestShutdownWithLiveLeases();
    TestManyCycles();
    TestSharedRegistry();
    if (failureCount == 0)
        std::cout << "Image lease tests passed.\n";
    return failureCount == 0 ? 0 : 1;
}

#include "HeadlessRunTests.h"
#include "PhantomCore.h"
#include "../TestRenderTarget.h"
#include <cstddef>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

using namespace PhantomCore;

namespace
{
    class FailingHiddenClient final : public IGameClient
    {
      public:
        explicit FailingHiddenClient(bool &shutdown) : shutdown_(shutdown)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &) override
        {
        }
        bool Update(const UpdateContext &) override
        {
            throw std::runtime_error("Expected hidden Update failure.");
        }
        void Render(const RenderContext &) override
        {
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void Shutdown() noexcept override
        {
            shutdown_ = true;
        }

      private:
        bool &shutdown_;
    };

    // The first Scene's start fails: the Scene manager shuts that Scene down and the Scene Client releases what
    // its own start made (OnClientShuttingDown), each before the failure goes on to Run.
    struct FailedStart final
    {
        bool sceneShutdown{};
        bool clientShutdown{};
    };

    class FailingStartScene final : public GameScene
    {
      public:
        explicit FailingStartScene(FailedStart &record) : record_(record)
        {
        }
        void Initialize(const EngineServices &) override
        {
            throw std::runtime_error("Expected Scene start failure.");
        }
        void Update(const UpdateContext &, SceneManager &) override
        {
        }
        void Render(const RenderContext &) override
        {
        }
        void Shutdown() noexcept override
        {
            record_.sceneShutdown = true;
        }

      private:
        FailedStart &record_;
    };

    class FailingStartClient final : public SceneGameClient
    {
      public:
        explicit FailingStartClient(FailedStart &record) : record_(record)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }

      protected:
        void RegisterScenes(SceneManager &scenes) override
        {
            static_cast<void>(scenes.RegisterScene("Failing", SceneRetention::KeepAlive,
                                                   [this] { return std::make_unique<FailingStartScene>(record_); }));
        }
        [[nodiscard]] std::string_view InitialSceneId() const noexcept override
        {
            return "Failing";
        }
        void OnClientShuttingDown() noexcept override
        {
            record_.clientShutdown = true;
        }

      private:
        FailedStart &record_;
    };

    class IdleScene final : public GameScene
    {
      public:
        void Update(const UpdateContext &, SceneManager &) override
        {
        }
        void Render(const RenderContext &) override
        {
        }
    };

    // A Scene game whose first Update fails after a normal start: the failure handler runs the Client's Shutdown,
    // which ends the SceneManager's borrow of EngineServices, so the services must still exist then.
    class FailingUpdateSceneClient final : public SceneGameClient
    {
      public:
        explicit FailingUpdateSceneClient(bool &shutdown) : shutdown_(shutdown)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = 64;
            config.windowHeight = 36;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }

      protected:
        void RegisterScenes(SceneManager &scenes) override
        {
            static_cast<void>(scenes.RegisterScene(
                "Idle", SceneRetention::KeepAlive, [] { return std::make_unique<IdleScene>(); }));
        }
        [[nodiscard]] std::string_view InitialSceneId() const noexcept override
        {
            return "Idle";
        }
        void OnClientUpdated(const UpdateContext &) override
        {
            throw std::runtime_error("Expected Scene client Update failure.");
        }
        void OnClientShuttingDown() noexcept override
        {
            shutdown_ = true;
        }

      private:
        bool &shutdown_;
    };
} // namespace

namespace
{
    // Renders one screen Canvas whose two rectangles share one batch, then
    // stops after the first one-second performance sample.
    class DrawStatisticsClient final : public IGameClient
    {
      public:
        explicit DrawStatisticsClient(std::optional<PerformanceStatistics> &sample) : sample_(sample)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = 64;
            config.windowHeight = 64;
            config.renderRateOverrideHz = 240.0;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &) override
        {
            static_cast<void>(CreatePanel(canvas_.Root(), {-32, -32, 32, 32}));
            static_cast<void>(CreatePanel(canvas_.Root(), {0, 0, 32, 32}));
        }
        bool Update(const UpdateContext &context) override
        {
            if (context.performance)
                sample_ = context.performance;
            return !context.performance && context.totalSeconds < 10.0;
        }
        void Render(const RenderContext &context) override
        {
            context.visual2DRendering->SubmitScreen(canvas_, context);
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void Shutdown() noexcept override
        {
        }

      private:
        std::optional<PerformanceStatistics> &sample_;
        Visual2DCanvas canvas_{{64, 64}};
    };

    // Screen and off-screen Canvases whose paint order alternates images and labels, so every
    // primitive is a batch of its own. Images, glyphs and meshes share one shader-visible heap,
    // so however they alternate, a frame changes descriptor heaps once.
    class DescriptorHeapClient final : public IGameClient
    {
      public:
        explicit DescriptorHeapClient(std::optional<PerformanceStatistics> &sample) : sample_(sample)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = 128;
            config.windowHeight = 64;
            config.renderRateOverrideHz = 240.0;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            constexpr std::array<std::uint8_t, 4> red{255, 0, 0, 255};
            const ImageHandle image = std::get<ImageHandle>(services.visual2DRendering->CreatePixelImage(1, 1, red));
            target_ = RequireRenderTarget(services.visual2DRendering->CreateCanvasRenderTarget(64, 64));
            for (auto *canvas : {&screen_, &texture_})
            {
                for (int index = 0; index < 3; ++index)
                {
                    const float x = -60.0F + 40.0F * static_cast<float>(index);
                    static_cast<void>(CreateSprite(canvas->Root(), {x, -30, 16, 16}, image));
                    auto &label = CreateLabel(canvas->Root(), {x + 16, -30, 24, 24}, L"A");
                    label.GetComponent<TextVisualComponent>()->SetFont({TextFontSource::System, L"Segoe UI"});
                }
            }
        }
        bool Update(const UpdateContext &context) override
        {
            if (context.performance)
                sample_ = context.performance;
            return !context.performance && context.totalSeconds < 10.0;
        }
        void Render(const RenderContext &context) override
        {
            context.visual2DRendering->RenderToTexture(texture_, target_, context);
            context.visual2DRendering->SubmitScreen(screen_, context);
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void Shutdown() noexcept override
        {
        }

      private:
        std::optional<PerformanceStatistics> &sample_;
        Visual2DCanvas screen_{{128, 64}};
        Visual2DCanvas texture_{{128, 64}};
        RenderTargetTextureHandle target_;
    };
} // namespace

namespace
{
    constexpr double RenderRateBaseHz = 100.0;
    constexpr double RenderRatePhaseSeconds = 0.5;
    constexpr RenderRateMode RenderRatePhases[]{RenderRateMode::Display, RenderRateMode::DisplayDouble,
                                                RenderRateMode::Unlimited};
    constexpr std::size_t RenderRatePhaseCount = sizeof(RenderRatePhases) / sizeof(RenderRatePhases[0]);

    struct RenderRateCounts
    {
        bool hadControl{};
        std::uint64_t updates[RenderRatePhaseCount]{};
        std::uint64_t renders[RenderRatePhaseCount]{};
    };

    // Runs each render rate mode for half a second on a 100 Hz base rate,
    // switching through the engine service, and counts Update and Render
    // calls per mode.
    class RenderRateClient final : public IGameClient
    {
      public:
        explicit RenderRateClient(RenderRateCounts &counts) : counts_(counts)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = 64;
            config.windowHeight = 64;
            config.renderRateOverrideHz = RenderRateBaseHz;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            control_ = services.renderRateControl;
            counts_.hadControl = control_ != nullptr;
        }
        bool Update(const UpdateContext &context) override
        {
            if (!control_)
                return false;
            if (!started_)
            {
                started_ = true;
                startSeconds_ = context.totalSeconds;
            }
            const auto phase =
                static_cast<std::size_t>((context.totalSeconds - startSeconds_) / RenderRatePhaseSeconds);
            if (phase >= RenderRatePhaseCount)
                return false;
            // The new mode applies from the next loop iteration, so the
            // first Render of a phase can still belong to the previous mode.
            control_->SetMode(RenderRatePhases[phase]);
            phase_ = phase;
            ++counts_.updates[phase];
            return true;
        }
        void Render(const RenderContext &) override
        {
            ++counts_.renders[phase_];
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void Shutdown() noexcept override
        {
        }

      private:
        RenderRateCounts &counts_;
        IRenderRateControl *control_{};
        bool started_{};
        double startSeconds_{};
        std::size_t phase_{};
    };

    bool InRange(const std::uint64_t value, const std::uint64_t low, const std::uint64_t high)
    {
        return value >= low && value <= high;
    }
} // namespace

int TestRenderRateModes()
{
    RenderRateCounts counts;
    if (Run(std::make_unique<RenderRateClient>(counts)) != EXIT_SUCCESS || !counts.hadControl)
    {
        std::cerr << "Run must provide the render rate control and finish the mode sequence.\n";
        return EXIT_FAILURE;
    }
    // Upper bounds are the exact frame budget of half a second plus the
    // frames at the phase edges; lower bounds leave room for a busy PC.
    const auto budget = static_cast<std::uint64_t>(RenderRateBaseHz * RenderRatePhaseSeconds);
    const bool displayOk = InRange(counts.renders[0], budget / 2, budget + 2);
    const bool doubleOk = InRange(counts.renders[1], budget + budget / 5, budget * 2 + 2);
    const bool unlimitedOk = InRange(counts.renders[2] + 2, counts.updates[2], counts.updates[2] + 4);
    const bool limitedBelowUpdates = counts.renders[0] < counts.updates[0] && counts.renders[1] < counts.updates[1];
    const bool limitedOk = displayOk && doubleOk && limitedBelowUpdates;
    if (!limitedOk || !unlimitedOk)
    {
        std::cerr << "Render rate modes rendered " << counts.renders[0] << " / " << counts.renders[1] << " / "
                  << counts.renders[2] << " frames for " << counts.updates[0] << " / " << counts.updates[1] << " / "
                  << counts.updates[2] << " updates (x1 / x2 / unlimited at 100 Hz, half a second each).\n";
        return EXIT_FAILURE;
    }
    std::cout << "Render rate modes rendered " << counts.renders[0] << " / " << counts.renders[1] << " / "
              << counts.renders[2] << " frames (x1 / x2 / unlimited at 100 Hz, half a second each).\n";
    return EXIT_SUCCESS;
}

int TestDrawStatistics()
{
    std::optional<PerformanceStatistics> measured;
    if (Run(std::make_unique<DrawStatisticsClient>(measured)) != EXIT_SUCCESS || !measured)
    {
        std::cerr << "The draw statistics run must publish one performance sample.\n";
        return EXIT_FAILURE;
    }
    const PerformanceStatistics &sample = *measured;
    if (sample.framesPerSecond == 0 || sample.drawCallsPerFrame != 1 || sample.peakDrawCallsPerFrame != 1)
    {
        std::cerr << "One batched rectangle Canvas must report one draw per frame: average "
                  << sample.drawCallsPerFrame << ", peak " << sample.peakDrawCallsPerFrame << ", fps "
                  << sample.framesPerSecond << ".\n";
        return EXIT_FAILURE;
    }
    if (sample.textGlyphRasterizations != 0 || sample.textAtlasEvictions != 0)
    {
        std::cerr << "A Canvas without text must report no glyph work: rasterized "
                  << sample.textGlyphRasterizations << ", evicted " << sample.textAtlasEvictions << ".\n";
        return EXIT_FAILURE;
    }
    std::cout << "Performance sample reports one batched draw per rendered frame.\n";
    return EXIT_SUCCESS;
}

int TestDescriptorHeapBinds()
{
    std::optional<PerformanceStatistics> measured;
    if (Run(std::make_unique<DescriptorHeapClient>(measured)) != EXIT_SUCCESS || !measured)
    {
        std::cerr << "The descriptor heap run must publish one performance sample.\n";
        return EXIT_FAILURE;
    }
    const PerformanceStatistics &sample = *measured;
    // Three images and three labels on each Canvas alternate, so a frame records at least twelve draws.
    if (sample.peakDrawCallsPerFrame < 12 || sample.peakDescriptorHeapBindsPerFrame != 1)
    {
        std::cerr << "Alternating images and text must change descriptor heaps once a frame: "
                  << sample.peakDescriptorHeapBindsPerFrame << " heap changes in a frame of up to "
                  << sample.peakDrawCallsPerFrame << " draws.\n";
        return EXIT_FAILURE;
    }
    std::cout << "Alternating images and text change descriptor heaps once a frame ("
              << sample.peakDrawCallsPerFrame << " draws).\n";
    return EXIT_SUCCESS;
}

int TestHeadlessRunError()
{
    bool shutdown = false;
    const auto result = Run(std::make_unique<FailingHiddenClient>(shutdown));
    if (result != EXIT_FAILURE || !shutdown)
    {
        std::cerr << "Hidden Run must fail without blocking and clean up the initialized Client.\n";
        return EXIT_FAILURE;
    }
    FailedStart failedStart;
    if (Run(std::make_unique<FailingStartClient>(failedStart)) != EXIT_FAILURE || !failedStart.sceneShutdown ||
        !failedStart.clientShutdown)
    {
        std::cerr << "A failed Scene start must shut the Scene and the Scene Client down before Run reports it.\n";
        return EXIT_FAILURE;
    }
    bool updateShutdown = false;
    if (Run(std::make_unique<FailingUpdateSceneClient>(updateShutdown)) != EXIT_FAILURE || !updateShutdown)
    {
        std::cerr << "A Scene game that fails in Update must shut down while the engine services still exist.\n";
        return EXIT_FAILURE;
    }
    std::cout << "Hidden fatal-error cleanup passed without a modal dialog, a failed Scene start included.\n";
    return EXIT_SUCCESS;
}

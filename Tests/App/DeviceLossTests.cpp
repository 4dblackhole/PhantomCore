#include "DeviceLossTests.h"
#include "PhantomCore.h"
#include <Windows.h>
#include <array>
#include <cstdint>
#include <cstdlib>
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
    // What one engine run told its sink, in the order it happened. "shutdown"
    // is added by the Client so the order against its cleanup can be checked.
    struct RunLog
    {
        std::vector<std::string> events;
        std::vector<std::string> records;
        std::vector<GraphicsDeviceLossReport> losses;
        std::vector<std::string> fatalErrors;
        // Whether the engine thread still had a quit message queued when the fatal error arrived.
        bool quitQueuedAtFatalError = false;
        std::optional<PerformanceStatistics> sample;
    };

    class RecordingSink final : public IEngineDiagnosticSink
    {
      public:
        explicit RecordingSink(RunLog &log) : log_(log)
        {
        }
        void OnEngineRecord(const std::string_view line) noexcept override
        {
            try
            {
                log_.records.emplace_back(line);
            }
            catch (...)
            {
            }
        }
        void OnGraphicsDeviceLost(const GraphicsDeviceLossReport &report) noexcept override
        {
            try
            {
                log_.losses.push_back(report);
                log_.events.emplace_back("lost");
            }
            catch (...)
            {
            }
        }
        FatalErrorPresentation OnFatalError(const std::string_view message) noexcept override
        {
            MSG queued{};
            log_.quitQueuedAtFatalError = PeekMessageW(&queued, nullptr, WM_QUIT, WM_QUIT, PM_NOREMOVE) != FALSE;
            try
            {
                log_.fatalErrors.emplace_back(message);
                log_.events.emplace_back("fatal");
            }
            catch (...)
            {
            }
            return FatalErrorPresentation::Handled;
        }
        void OnMainLoopStalled(const MainLoopStallReport &) noexcept override
        {
        }
        void OnMainLoopResumed(double) noexcept override
        {
        }

      private:
        RunLog &log_;
    };

    constexpr std::uint64_t FramesBeforeRemoval = 5;

    // Draws one panel every frame. With removeDevice the engine loses the
    // device after five frames; without it the run ends at the first
    // one-second performance sample.
    // Set for the one run that asks for the driver's GPU crash dumps.
    bool requestGpuCrashDumps = false;
    // Set for the one run that makes and releases an image in every Update and Render until the device is removed, and
    // releases one after that. (A texture made on a removed device would end the process inside D3D12.)
    bool churnImages = false;

    class DiagnosedClient final : public IGameClient
    {
      public:
        DiagnosedClient(RunLog &log, RecordingSink &sink, const bool removeDevice, const bool extendedData)
            : log_(log), sink_(sink), removeDevice_(removeDevice), extendedData_(extendedData)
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
            config.diagnostics.sink = &sink_;
            config.diagnostics.graphicsDeviceRemovedData = extendedData_;
            config.diagnostics.gpuCrashDumps = requestGpuCrashDumps;
            if (removeDevice_)
            {
                config.diagnostics.removeGraphicsDeviceAfterRenderedFrames = FramesBeforeRemoval;
            }
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            rendering_ = &services.visual2DRendering;
            static_cast<void>(CreatePanel(canvas_.Root(), {-32, -32, 32, 32}));
        }
        bool Update(const UpdateContext &context) override
        {
            if (context.performance)
                log_.sample = context.performance;
            ReplaceImage();
            const bool sampled = !removeDevice_ && context.performance.has_value();
            return !sampled && context.totalSeconds < 10.0;
        }
        void Render(const RenderContext &context) override
        {
            ++rendered_;
            ReplaceImage();
            context.visual2DRendering->SubmitScreen(canvas_, context);
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void Shutdown() noexcept override
        {
            try
            {
                log_.events.emplace_back("shutdown");
            }
            catch (...)
            {
            }
        }

      private:
        RunLog &log_;
        RecordingSink &sink_;
        bool removeDevice_;
        bool extendedData_;
        // Every image takes the slot of one released before, as soon as that is free.
        void ReplaceImage()
        {
            if (!churnImages)
                return;
            constexpr std::array<std::uint8_t, 4> pixel{255, 255, 255, 255};
            rendering_->ReleaseImage(image_);
            image_ = {};
            if (rendered_ >= FramesBeforeRemoval)
                return;
            const auto made = rendering_->CreatePixelImage(1, 1, pixel);
            if (const ImageHandle *const image = std::get_if<ImageHandle>(&made))
                image_ = *image;
        }

        Visual2DCanvas canvas_{{64, 64}};
        Visual2DRenderSystem *rendering_{};
        ImageHandle image_;
        std::uint64_t rendered_{};
    };

    // Each engine run gets its own thread, like the other device tests.
    int RunDiagnosed(RunLog &log, const bool removeDevice, const bool extendedData)
    {
        RecordingSink sink(log);
        int result = EXIT_SUCCESS;
        std::jthread engine(
            [&] { result = Run(std::make_unique<DiagnosedClient>(log, sink, removeDevice, extendedData)); });
        engine.join();
        return result;
    }

    bool HasRecord(const RunLog &log, const std::string_view prefix)
    {
        for (const std::string &record : log.records)
        {
            if (record.starts_with(prefix))
                return true;
        }
        return false;
    }

    bool Fail(const char *message)
    {
        std::cerr << message << '\n';
        return false;
    }

    bool CheckStartRecords(const RunLog &log, const bool extendedData)
    {
        const bool described = HasRecord(log, "graphics adapter: ") && HasRecord(log, "swap chain: 64x64, ");
        if (!described || !HasRecord(log, "window: 64x64 Windowed, "))
            return Fail("A diagnosed run must record the adapter, the swap chain and the window at start.");
        if (!HasRecord(log, extendedData ? "device removed data: on" : "device removed data: off"))
            return Fail("The start record must say whether device removed data is collected.");
        if (!HasRecord(log, "graphics options: validation ") || !HasRecord(log, "swap chain: 64x64, 2 buffers, tearing "))
            return Fail("By default the start record must show the validation and the usual two-buffer swap chain.");
        return true;
    }

    bool CheckHealthyRun()
    {
        RunLog log;
        if (RunDiagnosed(log, false, false) != EXIT_SUCCESS)
            return Fail("A run with a diagnostic sink and a working device must succeed.");
        if (!CheckStartRecords(log, false))
            return false;
        if (!log.losses.empty() || !log.fatalErrors.empty())
            return Fail("A working device must report neither a loss nor a fatal error.");
        if (log.records.size() != 5)
            return Fail("A run in which nothing changes must record only its five start lines.");
        if (!log.sample || log.sample->longestLoopSeconds <= 0.0)
            return Fail("The performance sample must carry the longest main-loop pass of its interval.");
        const PerformanceStatistics &sample = *log.sample;
        if (sample.graphicsMemoryUsageBytes > 0 && sample.graphicsMemoryBudgetBytes == 0)
            return Fail("Graphics memory use must come with the budget it is measured against.");
        std::cout << "Healthy run: " << log.records.size() << " start records, longest pass "
                  << sample.longestLoopSeconds * 1000.0 << " ms, graphics memory "
                  << sample.graphicsMemoryUsageBytes / (1024 * 1024) << " of "
                  << sample.graphicsMemoryBudgetBytes / (1024 * 1024) << " MB.\n";
        for (const std::string &record : log.records)
            std::cout << "  " << record << '\n';
        return true;
    }

    bool CheckLossReport(const GraphicsDeviceLossReport &report, const bool extendedData)
    {
        const bool named =
            report.failedCall && !report.failedCall->operation.empty() && report.failedCall->resultCode != 0;
        if (!named || report.removedReason == 0 || report.removedReasonName.empty())
            return Fail("The loss report must name the failed call, its result and the removal reason.");
        const bool sized = report.width == 64 && report.height == 64;
        if (!sized || report.renderIndex < FramesBeforeRemoval)
            return Fail("The loss report must carry the back buffer size and the last frame begun.");
        if (report.extendedData.has_value() != extendedData)
            return Fail("The loss report must say whether device removed data was collected.");
        if (extendedData && report.extendedData->empty())
            return Fail("Device removed data must have lines exactly when it was requested.");
        return true;
    }

    bool CheckLostRun(const bool extendedData)
    {
        RunLog log;
        if (RunDiagnosed(log, true, extendedData) != EXIT_FAILURE)
            return Fail("A run whose device was removed must end as a failure.");
        if (!CheckStartRecords(log, extendedData))
            return false;
        if (log.losses.size() != 1 || log.fatalErrors.size() != 1)
            return Fail("A removed device must be reported once as a loss and once as the fatal error.");
        // The loss is described while the renderer exists, the Client is then
        // shut down, and the fatal error comes last.
        const std::vector<std::string> expected{"lost", "shutdown", "fatal"};
        if (log.events != expected)
            return Fail("The order must be: loss report, Client shutdown, fatal error.");
        // The window is destroyed before the fatal error is reported. Its quit message must be gone by then,
        // or a message box the receiver shows would close at once.
        if (log.quitQueuedAtFatalError)
            return Fail("No quit message may be queued when the fatal error is reported.");
        if (log.fatalErrors.front().find("failed with HRESULT 0x") == std::string::npos)
            return Fail("The fatal error must keep the usual failed-call text.");
        const GraphicsDeviceLossReport &report = log.losses.front();
        if (!CheckLossReport(report, extendedData))
            return false;
        const std::vector<std::string> lines = report.extendedData.value_or(std::vector<std::string>{});
        std::cout << "Removed device (device removed data " << (extendedData ? "on" : "off") << "): "
                  << report.failedCall->operation << " -> " << report.removedReasonName << ", frame "
                  << report.renderIndex << ", " << lines.size() << " extended lines.\n";
        for (const std::string &line : lines)
            std::cout << "  " << line << '\n';
        return true;
    }
    // The driver's crash dumps were asked for. This test has no Aftermath library beside it (and may be
    // built without the calls), so the start record must say the dumps are off and why, device removed
    // data must take over, and the loss report must carry the same explanation and no dump.
    bool CheckCrashDumpRequest()
    {
        RunLog log;
        requestGpuCrashDumps = true;
        const int result = RunDiagnosed(log, true, true);
        requestGpuCrashDumps = false;
        if (result != EXIT_FAILURE || log.losses.size() != 1)
            return Fail("A removed device must be reported once when GPU crash dumps were asked for.");
        if (!HasRecord(log, "gpu crash dumps: off (") || !HasRecord(log, "device removed data: on"))
            return Fail("Without the Aftermath library the start record must say so and keep device removed data.");
        const GraphicsDeviceLossReport &report = log.losses.front();
        if (!CheckLossReport(report, true))
            return false;
        if (!report.gpuCrashDumpStatus.starts_with("off (") || !report.gpuCrashDump.empty())
            return Fail("A run without GPU crash dumps must report why and carry no dump.");
        std::cout << "GPU crash dumps requested: " << report.gpuCrashDumpStatus << ".\n";
        return true;
    }
} // namespace

int TestDeviceLoss()
{
    // Device removed data is a process-wide switch, so the runs without it come first.
    // A device removed on request has no command list history; the run with the
    // data on checks that the request reaches the report, not what a real hang leaves.
    if (!CheckHealthyRun() || !CheckLostRun(false))
        return EXIT_FAILURE;
    // The same report and order with image slots in use and waiting for frames a removed device never finishes.
    churnImages = true;
    const bool lostWithImages = CheckLostRun(false);
    churnImages = false;
    if (!lostWithImages || !CheckLostRun(true))
        return EXIT_FAILURE;
    if (!CheckCrashDumpRequest())
        return EXIT_FAILURE;
    std::cout << "Engine diagnostics passed: start records, performance sample, device loss report and order.\n";
    return EXIT_SUCCESS;
}

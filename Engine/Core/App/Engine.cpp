#include "App/Engine.h"
#include "App/MainLoopWatch.h"
#include "App/WindowFrontWatch.h"
#include "Diagnostics/NullEngineDiagnosticSink.h"
#include "Renderer/D3D12Renderer.h"

#include "System/ComApartment.h"
#include "System/HighResolutionClock.h"
#include "Window/Win32Window.h"

#include <Windows.h>
#include <d3d12sdklayers.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>


namespace PhantomCore
{
namespace
{
    // The validation messages the report keeps; the others (warnings, information) are left out.
    struct ReportedSeverity
    {
        D3D12_MESSAGE_SEVERITY d3d12;
        GraphicsDiagnostics::Severity severity;
    };
    constexpr std::array<ReportedSeverity, 2> ReportedSeverities{{
        {D3D12_MESSAGE_SEVERITY_ERROR, GraphicsDiagnostics::Severity::Error},
        {D3D12_MESSAGE_SEVERITY_CORRUPTION, GraphicsDiagnostics::Severity::Corruption},
    }};

    GraphicsDiagnostics ReadGraphicsDiagnostics(ID3D12InfoQueue& queue) noexcept
    {
        using Status = GraphicsDiagnostics::Status;
        // No memory for the messages ends the process (noexcept: std::terminate, then the crash dump).
        GraphicsDiagnostics result{Status::Collected, {}};
        std::vector<std::byte> storage;
        const auto count = queue.GetNumStoredMessages();
        for (UINT64 index = 0; index < count; ++index)
        {
            SIZE_T bytes{};
            if (FAILED(queue.GetMessage(index, nullptr, &bytes)))
                return {Status::ReadFailed, {}};
            storage.resize(bytes);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (FAILED(queue.GetMessage(index, message, &bytes)))
                return {Status::ReadFailed, {}};
            const auto kept = std::ranges::find(ReportedSeverities, message->Severity, &ReportedSeverity::d3d12);
            if (kept != ReportedSeverities.end())
                result.messages.push_back({kept->severity, message->pDescription});
        }
        return result;
    }

    double ValidRate(const double rate, const double fallback) noexcept
    {
        return rate > 1.0 ? rate : fallback;
    }

    // A set override above 1 Hz replaces the display refresh rate as the base render rate.
    [[nodiscard]] bool OverridesRenderRate(const EngineConfig& config) noexcept
    {
        return config.renderRateOverrideHz.has_value() && *config.renderRateOverrideHz > 1.0;
    }

    void Record(IEngineDiagnosticSink& sink, const std::string& line) noexcept
    {
        sink.OnEngineRecord(line);
    }

    // The names the engine record gives the window and render rate modes (string literals).
    constexpr std::array<std::pair<WindowMode, const char*>, 2> WindowModeNames{{
        {WindowMode::Windowed, "Windowed"},
        {WindowMode::Borderless, "Borderless"},
    }};
    constexpr std::array<std::pair<RenderRateMode, const char*>, 3> RenderRateModeNames{{
        {RenderRateMode::Display, "Display"},
        {RenderRateMode::DisplayDouble, "DisplayDouble"},
        {RenderRateMode::Unlimited, "Unlimited"},
    }};

    template <typename Mode, std::size_t Count>
    [[nodiscard]] const char* NameIn(const std::array<std::pair<Mode, const char*>, Count>& names,
                                     const Mode mode) noexcept
    {
        const auto entry = std::ranges::find(names, mode, &std::pair<Mode, const char*>::first);
        return entry != names.end() ? entry->second : "unknown";
    }

    [[nodiscard]] const char* Name(const WindowMode mode) noexcept
    {
        return NameIn(WindowModeNames, mode);
    }

    [[nodiscard]] const char* Name(const RenderRateMode mode) noexcept
    {
        return NameIn(RenderRateModeNames, mode);
    }

    [[nodiscard]] std::string Size(const std::uint32_t width, const std::uint32_t height)
    {
        return std::to_string(width) + "x" + std::to_string(height);
    }

    [[nodiscard]] std::string Hertz(const double rate)
    {
        return std::to_string(static_cast<std::uint64_t>(std::max(rate, 0.0) + 0.5)) + " Hz";
    }

    // What the run starts with. Later changes are recorded one line each.
    void RecordStart(
        IEngineDiagnosticSink& sink,
        const D3D12Renderer& renderer,
        const Win32Window& window,
        const RenderRateMode renderRate)
    {
        for (const std::string& line : renderer.StartupRecord())
            sink.OnEngineRecord(line);
        Record(sink, std::string("window: ") + Size(window.ClientWidth(), window.ClientHeight()) + " " +
            Name(window.Mode()) + ", display " + Hertz(window.RefreshRateHz()) + ", render rate " + Name(renderRate));
    }

    // Called from a handler, while the renderer still exists: a lost device is
    // described before anything is released. The exception that revealed the
    // loss continues afterwards and ends the run as a fatal error.
    void ReportDeviceLoss(D3D12Renderer& renderer, IEngineDiagnosticSink& sink) noexcept
    {
        try
        {
            std::string_view operation;
            std::uint32_t resultCode = 0;
            try
            {
                throw; // style-allow(throw): reads the failure being handled to learn the call that lost the device.
            }
            catch (const GraphicsDeviceLostError& lost) // style-allow(catch): as above
            {
                operation = lost.Operation();
                resultCode = lost.ResultCode();
            }
            catch (...) // style-allow(catch): another failure names no call; the report still goes out.
            {
            }
            if (const auto report = renderer.DeviceLossReport(operation, resultCode))
                sink.OnGraphicsDeviceLost(*report);
        }
        catch (...) // style-allow(catch): the report of a failure must not throw over the failure itself (noexcept).
        {
        }
    }

    // The window is destroyed while the exception unwinds, and that leaves a quit message in this thread's
    // queue. A message box that finds one closes at once, before anybody can read it. The run is over and
    // nothing is left to receive messages, so the queue is emptied before the error is shown.
    void DiscardQueuedMessages() noexcept
    {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
        }
    }

    void ReportFatalError(const std::exception &error, bool showDialog, IEngineDiagnosticSink& sink) noexcept
    {
        OutputDebugStringA("PhantomCore fatal error: ");
        OutputDebugStringA(error.what());
        OutputDebugStringA("\n");
        DiscardQueuedMessages();
        const bool handled = sink.OnFatalError(error.what()) == FatalErrorPresentation::Handled;
        if (showDialog && !handled)
            MessageBoxA(nullptr, error.what(), "PhantomCore fatal error", MB_OK | MB_ICONERROR);
    }

    void AdvanceDeadline(
        double& deadline,
        const double interval,
        const double now) noexcept
    {
        deadline += interval;
        if (deadline < now - interval)
        {
            deadline = now + interval;
        }
    }

    // The Client's requested mode. The loop copies it into the schedule at
    // the start of the next iteration, where the current time is known.
    class RenderRateService final : public IRenderRateControl
    {
    public:
        explicit RenderRateService(const RenderRateMode mode) noexcept
            : mode_(mode)
        {
        }

        [[nodiscard]] RenderRateMode Mode() const noexcept override
        {
            return mode_;
        }

        void SetMode(const RenderRateMode mode) noexcept override
        {
            mode_ = mode;
        }

    private:
        RenderRateMode mode_;
    };

    struct MainLoopState final
    {
        MainLoopState(
            const EngineConfig& config,
            IEngineDiagnosticSink& sink,
            const double refreshRateHz)
            : diagnosticSink(sink),
              recordedRefreshRate(Hertz(refreshRateHz)),
              recordedWindowMode(config.windowMode),
              recordedRenderRate(config.renderRateMode),
              audioInterval(
                  1.0 / ValidRate(config.audioUpdateRateHz, 500.0))
        {
            schedule.SetBaseRate(
                OverridesRenderRate(config) ? *config.renderRateOverrideHz : refreshRateHz,
                0.0);
            schedule.SetMode(config.renderRateMode, 0.0);
            schedule.SetBackgroundRate(config.backgroundRenderRateHz);
        }

        HighResolutionClock clock;
        // Whether the window came back in front this pass (UpdateContext::cameToFront).
        WindowFrontWatch front;
        bool cameToFront{};
        // Whether the window is behind another program's or minimized this pass (UpdateContext::inBackground).
        bool inBackground{};
        double totalSeconds{};
        std::uint64_t updateIndex{};
        std::uint64_t renderedFrames{};
        std::uint64_t updatesSinceStatisticsReport{};
        std::uint64_t rendersSinceStatisticsReport{};
        std::uint64_t drawCallsSinceStatisticsReport{};
        std::uint64_t peakDrawCallsSinceStatisticsReport{};
        std::uint64_t peakHeapBindsSinceStatisticsReport{};
        std::uint64_t glyphRasterizationsSinceStatisticsReport{};
        std::uint64_t atlasEvictionsSinceStatisticsReport{};
        std::uint64_t textAtlasPages{};
        double longestLoopSinceStatisticsReport{};
        double statisticsReportStartSeconds{};
        // Empty until the first reporting interval ends.
        std::optional<PerformanceStatistics> performance;
        // Diagnostics: the last values recorded, so only a change adds a line.
        // The Client's sink or Run's null sink; both outlive the loop.
        Borrowed<IEngineDiagnosticSink> diagnosticSink;
        std::string recordedRefreshRate;
        std::string recordedSize;
        WindowMode recordedWindowMode{};
        RenderRateMode recordedRenderRate{};
        // Background cap changes: recorded at most once per quiet period,
        // with the count of changes since the last line.
        bool lastBackgroundLimited{};
        std::uint64_t backgroundChangesSinceRecord{};
        double nextBackgroundRecordSeconds{};
        bool skippedGlyphsRecorded{};
        bool deviceRemovedForTest{};
        bool deviceHungForTest{};
        RenderSchedule schedule;
        const double audioInterval;
        double nextAudioUpdateTime{};
    };

    void RecordModeChanges(
        const Win32Window& window,
        const IRenderRateControl& renderRate,
        MainLoopState& state)
    {
        if (window.Mode() != state.recordedWindowMode)
        {
            state.recordedWindowMode = window.Mode();
            Record(*state.diagnosticSink, std::string("window mode: ") + Name(state.recordedWindowMode));
        }
        if (renderRate.Mode() != state.recordedRenderRate)
        {
            state.recordedRenderRate = renderRate.Mode();
            Record(*state.diagnosticSink, std::string("render rate: ") + Name(state.recordedRenderRate));
        }
    }

    // Switching windows quickly must not flood the record: after a line, the
    // next one waits this long and then reports the state and the change count.
    constexpr double BackgroundRecordQuietSeconds = 10.0;

    void RecordBackgroundChanges(MainLoopState& state)
    {
        const bool limited = state.schedule.IsBackgroundLimited();
        if (limited != state.lastBackgroundLimited)
        {
            state.lastBackgroundLimited = limited;
            ++state.backgroundChangesSinceRecord;
        }
        if (state.backgroundChangesSinceRecord == 0)
            return;
        if (state.totalSeconds < state.nextBackgroundRecordSeconds)
            return;
        std::string line = limited
            ? "render rate: background " + Hertz(1.0 / state.schedule.IntervalSeconds())
            : std::string("render rate: foreground");
        if (state.backgroundChangesSinceRecord > 1)
            line += " (" + std::to_string(state.backgroundChangesSinceRecord) + " focus changes)";
        Record(*state.diagnosticSink, line);
        state.backgroundChangesSinceRecord = 0;
        state.nextBackgroundRecordSeconds = state.totalSeconds + BackgroundRecordQuietSeconds;
    }

    // Once per run: the run goes on without those glyphs.
    void RecordSkippedGlyphs(MainLoopState& state, const TextRenderStatistics& text)
    {
        if (text.skippedGlyphs == 0 || state.skippedGlyphsRecorded)
            return;
        state.skippedGlyphsRecorded = true;
        Record(*state.diagnosticSink, "text: every glyph atlas page (" + std::to_string(text.atlasPages) +
            ") is in use, so " + std::to_string(text.skippedGlyphs) + " glyphs of one frame were not drawn");
    }

    void HandleWindowChanges(
        Win32Window& window,
        D3D12Renderer& renderer,
        IGameClient& client,
        const EngineConfig& config,
        const IRenderRateControl& renderRate,
        MainLoopState& state)
    {
        if (const std::optional<WindowSize> resized = window.ConsumeResize(); resized.has_value())
        {
            const WindowSize newSize = *resized;
            // The window reports its size once at start; only a new size is news.
            if (std::string size = Size(newSize.width, newSize.height); size != state.recordedSize)
            {
                Record(*state.diagnosticSink, "window size: " + size);
                state.recordedSize = std::move(size);
            }
            renderer.Resize(newSize.width, newSize.height);
            client.OnResize(newSize.width, newSize.height);
        }

        if (const std::optional<double> changedRate = window.ConsumeRefreshRateChange(); changedRate.has_value())
        {
            const double newRefreshRate = *changedRate;
            // The window reports its rate once at start; only a new value is news.
            if (std::string rate = Hertz(newRefreshRate); rate != state.recordedRefreshRate)
            {
                Record(*state.diagnosticSink, "display: " + rate);
                state.recordedRefreshRate = std::move(rate);
            }
            if (!OverridesRenderRate(config))
            {
                state.schedule.SetBaseRate(
                    ValidRate(newRefreshRate, 60.0),
                    state.totalSeconds);
            }
        }
        state.schedule.SetMode(renderRate.Mode(), state.totalSeconds);
        // Only the Render calls slow down behind another program's window.
        state.schedule.SetBackground(window.IsInBackground(), state.totalSeconds);
        state.inBackground = window.IsInBackground();
        state.cameToFront = state.front.Observe(state.inBackground);
        RecordModeChanges(window, renderRate, state);
        RecordBackgroundChanges(state);
    }

    [[nodiscard]] bool UpdateClient(
        IGameClient& client,
        const InputState& input,
        AudioSystem& audioSystem,
        const EngineConfig& config,
        const double rawDeltaSeconds,
        MainLoopState& state)
    {
        const UpdateContext updateContext{
            std::clamp(
                rawDeltaSeconds,
                0.0,
                config.maximumUpdateDeltaSeconds),
            state.totalSeconds,
            state.updateIndex++,
            input,
            audioSystem,
            state.performance,
            state.cameToFront,
            state.inBackground};

        // Update is intentionally unthrottled. Rendering and audio use
        // independent deadlines and never sleep this loop. In the
        // Unlimited render mode every Update is followed by one Render.
        const bool keepRunning = client.Update(updateContext);
        ++state.updatesSinceStatisticsReport;
        return keepRunning;
    }

    void ServiceAudio(
        AudioSystem& audioSystem,
        MainLoopState& state)
    {
        if (state.totalSeconds < state.nextAudioUpdateTime)
        {
            return;
        }

        audioSystem.Update();
        for (const auto& line : audioSystem.TakeRecords())
            Record(*state.diagnosticSink, "audio: " + line);
        AdvanceDeadline(
            state.nextAudioUpdateTime,
            state.audioInterval,
            state.totalSeconds);
    }

    [[nodiscard]] bool RenderIfDue(
        IGameClient& client,
        const Win32Window& window,
        D3D12Renderer& renderer,
        const EngineConfig& config,
        MainLoopState& state)
    {
        if (!state.schedule.IsDue(state.totalSeconds))
        {
            return true;
        }
        // A minimized window draws no frame. The images being read still move on, so a loading screen that waits
        // for them ends behind it.
        if (window.IsMinimized())
        {
            renderer.AdvanceImageLoads();
            return true;
        }

        // BeginFrame waits only when this back buffer is still in flight;
        // Client::Render records work into the opened command list.
        const RenderContext renderContext =
            renderer.BeginFrame(config.clearColor);
        client.Render(renderContext);
        renderer.EndFrame();

        ++state.renderedFrames;
        ++state.rendersSinceStatisticsReport;
        const std::uint64_t drawCalls = renderer.LastFrameDrawCalls();
        state.drawCallsSinceStatisticsReport += drawCalls;
        state.peakDrawCallsSinceStatisticsReport =
            std::max(state.peakDrawCallsSinceStatisticsReport, drawCalls);
        state.peakHeapBindsSinceStatisticsReport = std::max<std::uint64_t>(
            state.peakHeapBindsSinceStatisticsReport, renderer.LastFrameDescriptorHeapBinds());
        // The text counters describe the frame just recorded; the next BeginFrame clears them.
        const TextRenderStatistics text = renderer.TextRendering().Statistics();
        state.glyphRasterizationsSinceStatisticsReport += text.glyphRasterizations;
        state.atlasEvictionsSinceStatisticsReport += text.atlasEvictions;
        state.textAtlasPages = text.atlasPages;
        RecordSkippedGlyphs(state, text);
        state.schedule.MarkRendered(state.totalSeconds);

        const std::optional<std::uint64_t> exitAfter = config.autoExitAfterRenderedFrames;
        return !exitAfter.has_value() || state.renderedFrames < *exitAfter;
    }

    // A device test hook set to a frame count above zero fires once that many frames are rendered.
    [[nodiscard]] bool ReachedTestHookFrame(
        const std::optional<std::uint64_t>& afterFrames,
        const MainLoopState& state) noexcept
    {
        return afterFrames.has_value() && *afterFrames > 0 && state.renderedFrames >= *afterFrames;
    }

    // Test hook of EngineDiagnosticsConfig: loses the device once, on purpose.
    void RemoveDeviceIfRequested(
        D3D12Renderer& renderer,
        const EngineConfig& config,
        MainLoopState& state)
    {
        if (state.deviceRemovedForTest ||
            !ReachedTestHookFrame(config.diagnostics.removeGraphicsDeviceAfterRenderedFrames, state))
            return;
        state.deviceRemovedForTest = true;
        renderer.RemoveDeviceForDiagnosticsTest();
    }

    // Test hook of EngineDiagnosticsConfig: one frame the GPU never finishes.
    void HangDeviceIfRequested(
        D3D12Renderer& renderer,
        const EngineConfig& config,
        MainLoopState& state)
    {
        if (state.deviceHungForTest ||
            !ReachedTestHookFrame(config.diagnostics.hangGraphicsDeviceAfterRenderedFrames, state))
            return;
        state.deviceHungForTest = true;
        renderer.HangDeviceForDiagnosticsTest();
    }

    void RefreshPerformanceStatistics(const D3D12Renderer& renderer, MainLoopState& state)
    {
        const double elapsedSeconds =
            state.totalSeconds - state.statisticsReportStartSeconds;
        if (elapsedSeconds < 1.0)
        {
            return;
        }

        // The first interval creates the sample; later ones update it and count it again.
        PerformanceStatistics& performance =
            state.performance ? *state.performance : state.performance.emplace();
        performance.framesPerSecond =
            static_cast<std::uint64_t>(
                static_cast<double>(state.rendersSinceStatisticsReport) /
                    elapsedSeconds +
                0.5);
        performance.updatesPerSecond =
            static_cast<std::uint64_t>(
                static_cast<double>(state.updatesSinceStatisticsReport) /
                    elapsedSeconds +
                0.5);
        performance.drawCallsPerFrame =
            state.rendersSinceStatisticsReport == 0
                ? 0
                : (state.drawCallsSinceStatisticsReport + state.rendersSinceStatisticsReport / 2) /
                      state.rendersSinceStatisticsReport;
        performance.peakDrawCallsPerFrame = state.peakDrawCallsSinceStatisticsReport;
        performance.peakDescriptorHeapBindsPerFrame = state.peakHeapBindsSinceStatisticsReport;
        performance.longestLoopSeconds = state.longestLoopSinceStatisticsReport;
        // Zero when the adapter could not be asked.
        const GraphicsMemoryInfo memory = renderer.MemoryInfo().value_or(GraphicsMemoryInfo{});
        performance.graphicsMemoryUsageBytes = memory.usageBytes;
        performance.graphicsMemoryBudgetBytes = memory.budgetBytes;
        const TextureDescriptorUsage descriptors = renderer.DescriptorUsage();
        performance.textureDescriptorBlocks = descriptors.blocksInUse;
        performance.textureDescriptorBlockCapacity = descriptors.blockCapacity;
        performance.renderTargetDescriptors = descriptors.renderTargetDescriptorsInUse;
        performance.renderTargetDescriptorCapacity = descriptors.renderTargetDescriptorCapacity;
        performance.textAtlasPages = state.textAtlasPages;
        performance.textGlyphRasterizations = state.glyphRasterizationsSinceStatisticsReport;
        performance.textAtlasEvictions = state.atlasEvictionsSinceStatisticsReport;
        ++performance.measurementIndex;
        state.updatesSinceStatisticsReport = 0;
        state.rendersSinceStatisticsReport = 0;
        state.drawCallsSinceStatisticsReport = 0;
        state.peakDrawCallsSinceStatisticsReport = 0;
        state.peakHeapBindsSinceStatisticsReport = 0;
        state.glyphRasterizationsSinceStatisticsReport = 0;
        state.atlasEvictionsSinceStatisticsReport = 0;
        state.longestLoopSinceStatisticsReport = 0.0;
        state.statisticsReportStartSeconds = state.totalSeconds;
    }

    // Passes the window's word that the session is ending on to the Client, for the time the main loop runs: the
    // Client is initialized before it and shut down after it.
    class SessionEndRelay final : public IWindowSessionListener
    {
    public:
        SessionEndRelay(Win32Window& window, IGameClient& client) noexcept
            : window_(window),
              client_(client)
        {
            window_->ListenForSessionEnd(this);
        }
        ~SessionEndRelay()
        {
            window_->ListenForSessionEnd(nullptr);
        }
        SessionEndRelay(const SessionEndRelay&) = delete;
        SessionEndRelay& operator=(const SessionEndRelay&) = delete;

        void OnSessionEnding() noexcept override
        {
            client_->OnSessionEnding();
        }

    private:
        Borrowed<Win32Window> window_;
        Borrowed<IGameClient> client_;
    };

    void RunMainLoop(
        IGameClient& client,
        const InputState& input,
        Win32Window& window,
        D3D12Renderer& renderer,
        AudioSystem& audioSystem,
        const EngineConfig& config,
        const IRenderRateControl& renderRate,
        IEngineDiagnosticSink& diagnosticSink)
    {
        MainLoopState state(config, diagnosticSink, window.RefreshRateHz());
        state.recordedSize = Size(window.ClientWidth(), window.ClientHeight());
        // Without a Client sink nobody hears of a stall, so nothing watches for one.
        const std::optional<double> stallSeconds =
            config.diagnostics.sink != nullptr ? config.diagnostics.mainLoopStallSeconds : std::nullopt;
        MainLoopWatch watch(window.Handle(), stallSeconds, diagnosticSink);
        const SessionEndRelay sessionEnd(window, client);
        bool running = true;
        while (running && window.PumpMessages())
        {
            watch.Beat();
            // PumpMessages resets transient state and dispatches every
            // queued Raw Input message before the Client update.
            const double rawDeltaSeconds =
                state.clock.Tick(state.totalSeconds);
            // The time since the previous Tick is the length of the previous pass.
            state.longestLoopSinceStatisticsReport =
                std::max(state.longestLoopSinceStatisticsReport, rawDeltaSeconds);
            HandleWindowChanges(
                window,
                renderer,
                client,
                config,
                renderRate,
                state);
            running = UpdateClient(
                client,
                input,
                audioSystem,
                config,
                rawDeltaSeconds,
                state);
            window.ShowRequestedPointer();
            ServiceAudio(audioSystem, state);
            if (running)
            {
                running = RenderIfDue(
                    client,
                    window,
                    renderer,
                    config,
                    state);
                RemoveDeviceIfRequested(renderer, config, state);
                HangDeviceIfRequested(renderer, config, state);
            }
            RefreshPerformanceStatistics(renderer, state);
        }
    }

    // Window, renderer and audio, each after the one it needs. The Client is
    // initialized only after all three exist.
    void InitializeSubsystems(
        EngineConfig& config,
        InputState& input,
        Win32Window& window,
        D3D12Renderer& renderer,
        AudioSystem& audioSystem,
        IEngineDiagnosticSink& diagnosticSink,
        Microsoft::WRL::ComPtr<ID3D12InfoQueue>* diagnosticsQueue)
    {
        window.Initialize(
            WindowConfig{
                config.windowTitle,
                config.windowWidth,
                config.windowHeight,
                config.showWindow,
                config.windowMode,
                config.windowPosition},
            input);

        renderer.Initialize(
            window.Handle(),
            window.ClientWidth(),
            window.ClientHeight(),
            config.diagnostics,
            config.releasedImages);
        RecordStart(diagnosticSink, renderer, window, config.renderRateMode);

        if (diagnosticsQueue != nullptr)
        {
            static_cast<void>(renderer.Device()->QueryInterface(
                IID_PPV_ARGS(diagnosticsQueue->GetAddressOf())));
        }

        config.audio.nativeWindowHandle = window.Handle();
        if (const auto audioError = audioSystem.Initialize(
                config.audio,
                config.audioBackendFactory,
                config.audioClipBackendFactory))
        {
            // style-allow(throw): audio that cannot start on this PC is a real error; Run reports it.
            throw std::runtime_error(
                "Audio initialization failed: " + *audioError);
        }
    }

    [[nodiscard]] EngineServices MakeServices(
        D3D12Renderer& renderer,
        AudioSystem& audioSystem,
        Win32Window& window,
        RenderRateService& renderRate)
    {
        return EngineServices{renderer.MeshRendering(),
                              renderer.TextRendering(),
                              renderer.Visual2DRendering(),
                              audioSystem,
                              window,
                              &window,
                              &renderRate,
                              &window.TextInputHost(),
                              &renderer};
    }

    // Called from the handler of a failed run while the services still exist;
    // the caller rethrows the original exception afterwards.
    void ShutdownAfterFailure(
        IGameClient& client,
        const bool clientInitialized,
        D3D12Renderer& renderer,
        AudioSystem& audioSystem,
        IEngineDiagnosticSink& diagnosticSink) noexcept
    {
        ReportDeviceLoss(renderer, diagnosticSink);
        if (clientInitialized)
        {
            // Preserve the original failure if the device cannot wait.
            // Client cleanup must still happen before service teardown.
            try
            {
                renderer.WaitForGpu();
            }
            catch (...) // style-allow(catch): a device lost while a failure unwinds; the first failure is reported.
            {
            }
            client.Shutdown();
        }
        audioSystem.Shutdown();
    }
}

static int RunClient(std::unique_ptr<IGameClient> client,
                     Microsoft::WRL::ComPtr<ID3D12InfoQueue>* diagnosticsQueue)
{
    if (client == nullptr)
    {
        return EXIT_FAILURE;
    }

    bool showErrorDialog = true;
    // Where the run reports when the Client gives no sink. Declared before everything that borrows it (the services,
    // the main loop, the failure handlers), so it outlives them.
    NullEngineDiagnosticSink noDiagnostics;
    std::reference_wrapper<IEngineDiagnosticSink> diagnosticSink = noDiagnostics;
    try
    {
        EngineConfig config = client->GetEngineConfig();
        showErrorDialog = config.showWindow;
        if (config.diagnostics.sink != nullptr)
            diagnosticSink = *config.diagnostics.sink;
        // The Win32 main thread owns the message pump and must remain an
        // STA: the COM objects it makes expect one.
        const ComApartment comApartment(
            COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

        // Stack order is intentional.  The Client is initialized only
        // after the native window, renderer, and audio service exist.
        D3D12Renderer renderer;
        AudioSystem audioSystem;
        InputState input;
        Win32Window window;
        RenderRateService renderRate(config.renderRateMode);
        bool clientInitialized = false;

        // Keep failure cleanup inside the subsystem scope. Entering the
        // outer handler unwinds these local services, so a Client cleanup
        // performed there would use renderer and audio references after
        // their owners had already been destroyed.
        try
        {
            InitializeSubsystems(
                config,
                input,
                window,
                renderer,
                audioSystem,
                diagnosticSink,
                diagnosticsQueue);
        }
        catch (...) // style-allow(catch): the Client does not exist yet; releases the subsystems, then passes the failure on.
        {
            ShutdownAfterFailure(
                *client,
                false,
                renderer,
                audioSystem,
                diagnosticSink);
            throw; // style-allow(throw): as above
        }

        // Declared outside the try below: the Client borrows it (SceneManager)
        // until Shutdown, and the failure handler runs Shutdown after the try
        // block's locals are gone.
        const EngineServices services =
            MakeServices(renderer, audioSystem, window, renderRate);
        try
        {
            // Client resource creation uses the high-level mesh/material
            // service; root signatures and PSOs remain owned by Graphics.
            client->Initialize(services);
            clientInitialized = true;

            RunMainLoop(
                *client,
                input,
                window,
                renderer,
                audioSystem,
                config,
                renderRate,
                diagnosticSink);

            // Client scenes own D3D12 resources. First ensure no submitted
            // frame refers to them, then release Client resources while
            // the renderer/device and audio backend are still alive.
            renderer.WaitForGpu();
            client->Shutdown();
            clientInitialized = false;
            audioSystem.Shutdown();
            return EXIT_SUCCESS;
        }
        catch (...) // style-allow(catch): releases the Client before its services, then passes the failure on.
        {
            ShutdownAfterFailure(
                *client,
                clientInitialized,
                renderer,
                audioSystem,
                diagnosticSink);
            throw; // style-allow(throw): as above
        }
    }
    catch (const std::exception& exception) // style-allow(catch): the engine's one boundary for real errors (2-A).
    {
        ReportFatalError(exception, showErrorDialog, diagnosticSink);
        return EXIT_FAILURE;
    }
}

int Run(std::unique_ptr<IGameClient> client)
{
    return RunClient(std::move(client), nullptr);
}

int RunWithGraphicsDiagnostics(std::unique_ptr<IGameClient> client, GraphicsDiagnostics& diagnostics)
{
    diagnostics = {};
    // Keep the backend queue alive through renderer and Client teardown.
    Microsoft::WRL::ComPtr<ID3D12InfoQueue> queue;
    const int exitCode = RunClient(std::move(client), &queue);
    if (queue)
        diagnostics = ReadGraphicsDiagnostics(*queue.Get());
    return exitCode;
}

} // namespace PhantomCore

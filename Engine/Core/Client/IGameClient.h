#pragma once

#include "App/RenderSchedule.h"
#include "Diagnostics/EngineDiagnostics.h"
#include "Input/Input.h"
#include "Input/TextInputHost.h"
#include "Mesh/MeshRendering.h"
#include "Rendering/OffscreenRendering.h"
#include "Rendering/ReleasedImageCache.h"
#include "Rendering/RenderContext.h"
#include "System/AudioSystem.h"
#include "System/Borrowed.h"
#include "Text/TextRendering.h"
#include "Visual2D/Visual2DRendering.h"
#include "Window/WindowControl.h"

#include <cstdint>
#include <optional>
#include <string>


// Engine-owned measurement data. The Client decides whether, where, and
// how to present these values. UpdateContext::performance is empty during
// the first reporting interval, before the first sample exists.
namespace PhantomCore
{
struct PerformanceStatistics final
{
    std::uint64_t framesPerSecond{};
    std::uint64_t updatesPerSecond{};
    // GPU draw calls recorded per rendered frame in the interval: rounded
    // average and largest single frame. Batching merges consecutive
    // primitives that share a pipeline and texture page into one draw.
    std::uint64_t drawCallsPerFrame{};
    std::uint64_t peakDrawCallsPerFrame{};
    // The most descriptor heap changes in one frame of the interval. Images, text and meshes share one
    // shader-visible heap, so it is one at most however they alternate.
    std::uint64_t peakDescriptorHeapBindsPerFrame{};
    // The shader-visible texture heap at the end of the interval: blocks of 64 descriptors in use (texture sets,
    // mesh material sets, glyph atlases) and the single descriptors of render targets, each against its capacity.
    std::uint64_t textureDescriptorBlocks{};
    std::uint64_t textureDescriptorBlockCapacity{};
    std::uint64_t renderTargetDescriptors{};
    std::uint64_t renderTargetDescriptorCapacity{};
    // The longest single pass of the main loop in the interval: message pump,
    // Update, audio service and a Render when one was due. A stall shows here
    // even when the per-second counts still look healthy.
    double longestLoopSeconds{};
    // Graphics memory of this process at the end of the interval, against the
    // budget Windows currently gives it. Both are zero when the adapter
    // cannot be asked.
    std::uint64_t graphicsMemoryUsageBytes{};
    std::uint64_t graphicsMemoryBudgetBytes{};
    // Screen text: glyph atlas pages at the end of the interval, and the glyphs
    // rasterized and the atlas pages emptied for reuse during it. Rasterizing or
    // emptying in every interval means the atlas is too small for what is shown.
    std::uint64_t textAtlasPages{};
    std::uint64_t textGlyphRasterizations{};
    std::uint64_t textAtlasEvictions{};
    std::uint64_t measurementIndex{};
};

// Returned before any runtime subsystem exists. It lets the Client
// describe the window, scheduling, and audio requirements to Run.
struct EngineConfig
{
    std::wstring windowTitle{L"My Rhythm Game"};
    std::uint32_t windowWidth{1280};
    std::uint32_t windowHeight{720};
    WindowMode windowMode{WindowMode::Windowed};
    // Client-area position on the monitor; empty uses the mode's default placement.
    std::optional<WindowPosition> windowPosition{};
    ClearColor clearColor{
        240.0F / 255.0F,
        248.0F / 255.0F,
        1.0F,
        1.0F};

    AudioConfig audio{};
    AudioBackendFactory audioBackendFactory{};
    AudioClipBackendFactory audioClipBackendFactory{};
    double audioUpdateRateHz{500.0};
    // Base render rate in Hz. Empty uses the display refresh rate, and so does a rate of 1 or less.
    std::optional<double> renderRateOverrideHz;
    // Frames per base-rate period, or one frame per Update (Unlimited).
    RenderRateMode renderRateMode{RenderRateMode::Display};
    // Most frames per second while the shown window is behind another
    // program's window. Empty renders at the normal rate, and so does a rate of
    // 1 or less. Update, input, and audio keep their rates. Hidden and
    // minimized windows are not affected.
    std::optional<double> backgroundRenderRateHz{DefaultBackgroundRenderRateHz};
    double maximumUpdateDeltaSeconds{0.1};

    // How much the renderer keeps of Visual2D file images whose last user let go: drawn again, they are not read and
    // uploaded again (Visual2DRenderSystem::ReleaseImage). Nothing by default.
    ReleasedImageLimits releasedImages{};

    // Hidden runs also suppress modal fatal-error dialogs; errors remain logged.
    bool showWindow{true};
    // Ends the run after this many rendered frames; empty runs until the Client stops.
    std::optional<std::uint64_t> autoExitAfterRenderedFrames;

    // Where engine records, a lost graphics device and the fatal error go.
    EngineDiagnosticsConfig diagnostics{};
};

// Non-owning services created by Run. They remain valid from Initialize
// through the start of Shutdown; Client code must not release them or
// retain them after Shutdown.
struct EngineServices
{
    // Never empty: whoever makes an EngineServices (Run, a test) lends every one of these and the window.
    Borrowed<MeshRenderSystem> meshRendering;
    Borrowed<TextRenderSystem> textRendering;
    Borrowed<Visual2DRenderSystem> visual2DRendering;
    Borrowed<AudioSystem> audio;
    // The window's client size now. Read it where the size is needed; a copy taken at Initialize goes stale after a
    // resolution change (OnResize also reports each new size). Run lends its window; tests lend a FixedWindowSize.
    Borrowed<const IWindowSize> window;
    IWindowControl *windowControl{}; // Nullable in offscreen/test contexts.
    IRenderRateControl *renderRateControl{}; // Nullable in offscreen/test contexts.
    ITextInputHost *textInput{}; // Nullable in offscreen/test contexts.
    IOffscreenRenderer *offscreen{}; // Nullable in test contexts.
    // Lends this object to Borrowed (see BorrowAnchor): a SceneManager borrows it from Initialize to Shutdown.
    [[nodiscard]] const BorrowAnchor &Borrows() const noexcept
    {
        return borrows_;
    }

    // Last member, so it is checked first when this object goes: no Borrowed may still point at it. Public only so
    // that EngineServices stays an aggregate (a private member would stop the brace initialization); use Borrows().
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

// One Update invocation. deltaSeconds is QPC-derived and clamped by
// EngineConfig. Input carries both current state and ordered Raw Input
// events with their original QPC timestamps.
struct UpdateContext
{
    double deltaSeconds{};
    double totalSeconds{};
    std::uint64_t updateIndex{};
    const InputState& input; // style-allow(reference-member): one Update call
    AudioSystem& audio;      // style-allow(reference-member): one Update call
    // Empty until the first reporting interval has been measured.
    std::optional<PerformanceStatistics> performance;
    // True for the first Update after the window came back in front of other programs' windows (another program was
    // active, or the window was minimized), as when the player returns from Explorer.
    bool cameToFront{};
    // True while the window is behind another program's window or minimized (the stretch cameToFront ends). For what a
    // game keeps to itself only while it is in front, such as an audio device held alone.
    bool inBackground{};
};

// Contract implemented by a game-specific Client project.
// Normal lifecycle: GetEngineConfig -> Initialize ->
// [Update / Render / OnResize / OnSessionEnding]* -> Shutdown.
class IGameClient
{
public:
    virtual ~IGameClient();

    [[nodiscard]] virtual EngineConfig GetEngineConfig() const = 0;
    virtual void Initialize(const EngineServices& services) = 0;
    [[nodiscard]] virtual bool Update(const UpdateContext& context) = 0;
    virtual void Render(const RenderContext& context) = 0;
    virtual void OnResize(std::uint32_t width, std::uint32_t height) = 0;
    virtual void Shutdown() noexcept = 0;
    // Windows is ending the session (shut down, restart, sign out) and may end this process as soon as this returns,
    // without Shutdown: what must not be lost is on disk before it returns, well inside the about five seconds
    // Windows gives. Called while the main loop runs, on its thread, from inside the window's message handling: an
    // Update or Render that waits on a dialog, or a window drag, may be in the middle of its work. So it only saves;
    // it does not touch Scenes, the renderer, audio or the window. The loop goes on afterwards as before, and it may
    // be called again. The default saves nothing.
    virtual void OnSessionEnding() noexcept;
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

private:
    // In the interface, so every implementation lends itself; checked after the implementation's members are gone.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

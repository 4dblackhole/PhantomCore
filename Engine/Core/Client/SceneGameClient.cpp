#include "Client/SceneGameClient.h"
#include "Contract/ContractFailure.h"



namespace PhantomCore
{
namespace
{
    [[nodiscard]] bool AnyMouseButtonDown(const InputState& input) noexcept
    {
        for (std::size_t button = 0; button < static_cast<std::size_t>(MouseButton::Count); ++button)
            if (input.IsMouseButtonDown(static_cast<MouseButton>(button)))
                return true;
        return false;
    }
} // namespace

SceneGameClient::~SceneGameClient() = default;

void SceneGameClient::Initialize(const EngineServices& services)
{
    if (initialized_)
        FailContract("SceneGameClient is already initialized.");

    screenVisuals_.Initialize(
        services.visual2DRendering,
        {static_cast<float>(services.window.ClientSize().width),
            static_cast<float>(services.window.ClientSize().height)});
    scenes_.Initialize(services);
    try
    {
        RegisterScenes(scenes_);
        // RegisterScenes registers the scene InitialSceneId names; a game that does not has a bug.
        if (!scenes_.Start(InitialSceneId()))
            FailContract("The initial game scene is not registered.");
        OnClientInitialized(services);
        initialized_ = true;
    }
    catch (...) // style-allow(catch): releases what a failed start made, then passes the real error on to Run.
    {
        // A derived Client may have created root-level resources in its
        // initialization hook before a later step throws. Shutdown's resets
        // of initialized_ and the playback timer find both still unset.
        Shutdown();
        throw; // style-allow(throw): as above
    }
}

bool SceneGameClient::Update(const UpdateContext& context)
{
    if (!initialized_)
    {
        return false;
    }

    screenVisuals_.Update(context.deltaSeconds);
    bool keepRunning = false;
    const bool claimed = !scenesHoldPointer_ && ClaimsPointer(context);
    scenesHoldPointer_ = !claimed && AnyMouseButtonDown(context.input);
    if (claimed)
    {
        // A copy only on the Updates an overlay holds the pointer; the Scenes see the keys alone.
        const InputState withoutPointer = context.input.WithoutPointer();
        const UpdateContext sceneContext{context.deltaSeconds, context.totalSeconds, context.updateIndex,
                                         withoutPointer, context.audio, context.performance};
        keepRunning = scenes_.Update(sceneContext);
    }
    else
        keepRunning = scenes_.Update(context);
    OnClientUpdated(context);
    playbackMaintenanceSeconds_ += context.deltaSeconds;
    if (playbackMaintenanceSeconds_ >= 0.002)
    {
        playbackMaintenanceSeconds_ = 0;
        audioPlayback_.Update();
    }
    return keepRunning;
}

void SceneGameClient::Render(
    const RenderContext& context)
{
    if (initialized_)
    {
        scenes_.Render(context);
        screenVisuals_.Render(context);
        OnClientRendered(context);
    }
}

void SceneGameClient::OnResize(
    const std::uint32_t width,
    const std::uint32_t height)
{
    if (initialized_)
    {
        screenVisuals_.OnResize(width, height);
        scenes_.OnResize(width, height);
    }
}

void SceneGameClient::Shutdown() noexcept
{
    OnClientShuttingDown();
    scenes_.Shutdown();
    screenVisuals_.Shutdown();
    audioPlayback_.StopAll();
    initialized_ = false;
    scenesHoldPointer_ = false;
    playbackMaintenanceSeconds_ = 0;
}

AudioPlaybackManager& SceneGameClient::AudioPlayback() noexcept
{
    return audioPlayback_;
}

const AudioPlaybackManager& SceneGameClient::AudioPlayback() const noexcept
{
    return audioPlayback_;
}

ScreenVisual2DManager& SceneGameClient::ScreenVisuals() noexcept
{
    return screenVisuals_;
}

const ScreenVisual2DManager&
    SceneGameClient::ScreenVisuals() const noexcept
{
    return screenVisuals_;
}

SceneManager& SceneGameClient::Scenes() noexcept
{
    return scenes_;
}

const SceneManager& SceneGameClient::Scenes() const noexcept
{
    return scenes_;
}

void SceneGameClient::OnClientInitialized(const EngineServices&)
{
}

bool SceneGameClient::ClaimsPointer(const UpdateContext&)
{
    return false;
}

void SceneGameClient::OnClientUpdated(const UpdateContext&)
{
}

void SceneGameClient::OnClientRendered(const RenderContext&)
{
}

void SceneGameClient::OnClientShuttingDown() noexcept
{
}

} // namespace PhantomCore

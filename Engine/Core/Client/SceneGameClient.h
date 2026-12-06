#pragma once

#include "Client/IGameClient.h"
#include "Scene/SceneManager.h"
#include "System/AudioPlaybackManager.h"
#include "Visual2D/ScreenVisual2DManager.h"

#include <string_view>


// Client contract adapter for games organized as switchable scenes.
// Initialize creates the manager, calls RegisterScenes, then activates
// InitialSceneId.  All later callbacks are forwarded to SceneManager.
namespace PhantomCore
{
class SceneGameClient : public IGameClient
{
public:
    ~SceneGameClient() override;

    void Initialize(const EngineServices& services) final;
    [[nodiscard]] bool Update(const UpdateContext& context) final;
    void Render(const RenderContext& context) final;
    void OnResize(std::uint32_t width, std::uint32_t height) final;
    void Shutdown() noexcept final;

    // Shared by all Scenes in this Client; Scene transitions do not stop it.
    // Pass this service to Scene factories that need managed playback.
    [[nodiscard]] AudioPlaybackManager& AudioPlayback() noexcept;
    [[nodiscard]] const AudioPlaybackManager& AudioPlayback() const noexcept;

    // Owns screen Canvas trees and image registrations for this Client.
    // Pass it to Scene factories instead of submitting Canvas trees there.
    [[nodiscard]] ScreenVisual2DManager& ScreenVisuals() noexcept;
    [[nodiscard]] const ScreenVisual2DManager&
        ScreenVisuals() const noexcept;

protected:
    virtual void RegisterScenes(SceneManager& scenes) = 0;
    [[nodiscard]] virtual std::string_view InitialSceneId() const noexcept = 0;

    [[nodiscard]] SceneManager& Scenes() noexcept;
    [[nodiscard]] const SceneManager& Scenes() const noexcept;

    // These hooks preserve SceneGameClient's ownership of SceneManager
    // while allowing a root Client to add game-wide behavior such as a
    // performance overlay after Scene rendering.
    virtual void OnClientInitialized(const EngineServices& services);
    // Asked before the Scenes update. True when a game-wide overlay drawn above every Scene holds the pointer this
    // Update (it lies under the pointer, or a press that began on it is held): the Scenes then get the input without
    // the pointer (InputState::WithoutPointer), and OnClientUpdated still gets all of it. A press the Scenes got stays
    // theirs: while any mouse button they saw pressed is held, this is not asked, so a drag that began on a Scene keeps
    // going over the overlay. The default claims nothing.
    [[nodiscard]] virtual bool ClaimsPointer(const UpdateContext& context);
    virtual void OnClientUpdated(const UpdateContext& context);
    virtual void OnClientRendered(const RenderContext& context);
    virtual void OnClientShuttingDown() noexcept;

private:
    // Declared before scenes_ so it also outlives Scene destructors.
    AudioPlaybackManager audioPlayback_;
    // Also declared before scenes_: a destroyed Scene's ScreenCanvasHandle removes its Canvas here.
    ScreenVisual2DManager screenVisuals_;
    SceneManager scenes_;
    bool initialized_{};
    // A mouse button is held since a press the Scenes got (an unclaimed Update); ClaimsPointer waits for its release.
    bool scenesHoldPointer_{};
    double playbackMaintenanceSeconds_{};
};

} // namespace PhantomCore

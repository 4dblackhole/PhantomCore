#include "PointerClaimTests.h"
#include "InputStateTestAccess.h"
#include "PhantomCore.h"

#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

using namespace PhantomCore;

namespace
{
    // What one Update showed the Scene and the client's own update.
    struct Seen final
    {
        bool sceneClicked{};
        bool scenePointerInside{};
        bool sceneKey{};
        bool clientClicked{};
        int sceneUpdates{};
    };

    // Where the Scene records: the client points it at the Update being fed.
    struct SeenSlot final
    {
        std::reference_wrapper<Seen> current;
    };

    class RecordingScene final : public GameScene
    {
    public:
        explicit RecordingScene(SeenSlot& slot) : slot_(slot) {}
        void Update(const UpdateContext& context, SceneManager&) override
        {
            Seen& seen = slot_.current.get();
            ++seen.sceneUpdates;
            seen.sceneClicked = context.input.WasMouseButtonPressed(MouseButton::Left);
            seen.scenePointerInside = context.input.IsMouseInsideWindow();
            seen.sceneKey = context.input.WasKeyPressed('F');
        }
        void Render(const RenderContext&) override {}

    private:
        // The client's; the client owns the SceneManager that destroys this Scene.
        SeenSlot& slot_;
    };

    // Feeds two made-up Updates (a click and a key) from its first Render: one claimed, one not.
    class ClaimClient final : public SceneGameClient
    {
    public:
        ClaimClient(Seen& claimed, Seen& unclaimed) : claimed_(claimed), unclaimed_(unclaimed) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = 64;
            config.windowHeight = 36;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.autoExitAfterRenderedFrames = 2;
            return config;
        }

    protected:
        void RegisterScenes(SceneManager& scenes) override
        {
            if (!scenes.RegisterScene<RecordingScene>("Recording", SceneRetention::KeepAlive, std::ref(slot_)))
                throw std::runtime_error("The recording Scene was not registered.");
        }
        [[nodiscard]] std::string_view InitialSceneId() const noexcept override { return "Recording"; }
        [[nodiscard]] bool ClaimsPointer(const UpdateContext&) override { return claim_; }
        void OnClientUpdated(const UpdateContext& context) override
        {
            slot_.current.get().clientClicked = context.input.WasMouseButtonPressed(MouseButton::Left);
        }
        void OnClientRendered(const RenderContext&) override
        {
            if (fed_)
                return;
            fed_ = true;
            Feed(true, claimed_);
            Feed(false, unclaimed_);
        }

    private:
        void Feed(const bool claim, Seen& seen)
        {
            InputState input;
            InputStateTestAccess::Begin(input);
            InputStateTestAccess::Key(input, true, 1);
            InputStateTestAccess::Press(input, 2);
            InputStateTestAccess::Point(input, 10, 10);
            AudioSystem* const audio = audio_;
            if (audio == nullptr)
                throw std::runtime_error("The test client has no audio system.");
            claim_ = claim;
            slot_.current = std::ref(seen);
            const UpdateContext context{0.001, 1.0, 1, input, *audio, std::nullopt};
            static_cast<void>(Update(context));
            claim_ = false;
            slot_.current = std::ref(scratch_);
        }
        void OnClientInitialized(const EngineServices& services) override { audio_ = &services.audio; }

        Seen& claimed_;
        Seen& unclaimed_;
        Seen scratch_;
        // Where the Scene and the client's update record the Update being fed; scratch for the engine's own.
        SeenSlot slot_{std::ref(scratch_)};
        AudioSystem* audio_{}; // The engine's, for the run.
        bool claim_{};
        bool fed_{};
    };
} // namespace

int TestPointerClaim()
{
    try
    {
        Seen claimed;
        Seen unclaimed;
        if (Run(std::make_unique<ClaimClient>(claimed, unclaimed)) != 0)
            throw std::runtime_error("The pointer claim run failed.");
        if (claimed.sceneUpdates != 1 || unclaimed.sceneUpdates != 1)
            throw std::runtime_error("The fed Updates did not reach the Scene once each (" + std::to_string(claimed.sceneUpdates) + ", " + std::to_string(unclaimed.sceneUpdates) + ").");
        const bool shielded = !claimed.sceneClicked && !claimed.scenePointerInside;
        if (!shielded || !claimed.sceneKey || !claimed.clientClicked)
            throw std::runtime_error("A claimed Update must give the Scene the keys only and the client everything.");
        const bool passed = unclaimed.sceneClicked && unclaimed.scenePointerInside;
        if (!passed || !unclaimed.sceneKey || !unclaimed.clientClicked)
            throw std::runtime_error("An unclaimed Update must give the Scene the whole input.");
        std::cout << "Pointer claim: a claimed Update reaches the Scene without the pointer; an unclaimed one whole.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Pointer claim failed: " << error.what() << '\n';
        return 1;
    }
}

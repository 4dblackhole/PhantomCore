#include "PointerClaimTests.h"
#include "InputStateTestAccess.h"
#include "PhantomCore.h"

#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace PhantomCore;

namespace
{
    // What one fed Update showed the Scene and the client.
    struct Seen final
    {
        bool sceneClicked{};
        bool sceneButtonDown{};
        bool scenePointerInside{};
        bool sceneKey{};
        bool sceneCameToFront{};
        bool sceneInBackground{};
        bool clientClicked{};
        bool asked{};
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
            seen.sceneButtonDown = context.input.IsMouseButtonDown(MouseButton::Left);
            seen.scenePointerInside = context.input.IsMouseInsideWindow();
            seen.sceneKey = context.input.WasKeyPressed('F');
            seen.sceneCameToFront = context.cameToFront;
            seen.sceneInBackground = context.inBackground;
        }
        void Render(const RenderContext&) override {}

    private:
        // The client's; the client owns the SceneManager that destroys this Scene.
        SeenSlot& slot_;
    };

    // The left button in one fed Update.
    enum class Button
    {
        Up,
        Pressed,  // pressed in this Update
        Held,     // down since an earlier Update
        Released, // released in this Update
    };

    // One fed Update: whether the overlay wants the pointer, the button, and whether the window came back in front.
    struct Step final
    {
        bool overlayWants{};
        Button button{};
        bool cameToFront{};
        bool inBackground{};
    };

    // Feeds made-up Updates from its first Render, each with a key press and the pointer inside the window.
    class ClaimClient final : public SceneGameClient
    {
    public:
        ClaimClient(std::vector<Step> steps, std::vector<Seen>& seen) : steps_(std::move(steps)), seen_(seen) {}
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
        [[nodiscard]] bool ClaimsPointer(const UpdateContext&) override
        {
            slot_.current.get().asked = true;
            return wants_;
        }
        void OnClientUpdated(const UpdateContext& context) override
        {
            slot_.current.get().clientClicked = context.input.WasMouseButtonPressed(MouseButton::Left);
        }
        void OnClientRendered(const RenderContext&) override
        {
            if (fed_)
                return;
            fed_ = true;
            seen_.resize(steps_.size());
            InputState input;
            for (std::size_t index = 0; index < steps_.size(); ++index)
                Feed(input, steps_[index], seen_[index]);
            slot_.current = std::ref(scratch_);
        }
        void OnClientInitialized(const EngineServices& services) override { audio_ = services.audio.Get(); }

    private:
        void Feed(InputState& input, const Step& step, Seen& seen)
        {
            // Held state carries over from the last fed Update; edges are this Update's only.
            InputStateTestAccess::Begin(input);
            InputStateTestAccess::Key(input, false, 1);
            InputStateTestAccess::Key(input, true, 2);
            if (step.button == Button::Pressed)
                InputStateTestAccess::Press(input, 3);
            if (step.button == Button::Released)
                InputStateTestAccess::Release(input, 3);
            InputStateTestAccess::Point(input, 10, 10);
            AudioSystem* const audio = audio_;
            if (audio == nullptr)
                throw std::runtime_error("The test client has no audio system.");
            wants_ = step.overlayWants;
            slot_.current = std::ref(seen);
            // Behind another window on the Updates before the one that comes to the front.
            const UpdateContext context{0.001, 1.0, 1, input, *audio, std::nullopt, step.cameToFront, step.inBackground};
            static_cast<void>(Update(context));
            wants_ = false;
        }

        const std::vector<Step> steps_;
        std::vector<Seen>& seen_;
        Seen scratch_;
        // Where the Scene and the client record the Update being fed; scratch for the engine's own.
        SeenSlot slot_{std::ref(scratch_)};
        AudioSystem* audio_{}; // The engine's, for the run.
        bool wants_{};
        bool fed_{};
    };

    [[nodiscard]] std::vector<Seen> Feed(std::vector<Step> steps)
    {
        std::vector<Seen> seen;
        // Each engine run gets its own thread and so a fresh Win32 message queue, like the other device tests.
        int result = 1;
        std::jthread engine([&] { result = Run(std::make_unique<ClaimClient>(std::move(steps), seen)); });
        engine.join();
        if (result != 0)
            throw std::runtime_error("The pointer claim run failed.");
        for (const Seen& update : seen)
            if (update.sceneUpdates != 1)
                throw std::runtime_error("Every fed Update must reach the Scene once.");
        return seen;
    }

    void Require(const bool condition, const char* const message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    [[nodiscard]] bool Shielded(const Seen& seen) noexcept
    {
        return !seen.sceneClicked && !seen.sceneButtonDown && !seen.scenePointerInside;
    }
} // namespace

int TestPointerClaim()
{
    try
    {
        // A press on the overlay: claimed, held while dragged off it, then released.
        const auto onOverlay = Feed({{true, Button::Pressed}, {true, Button::Held}, {true, Button::Released}});
        Require(Shielded(onOverlay[0]) && onOverlay[0].sceneKey && onOverlay[0].clientClicked,
                "A claimed Update gives the Scene the keys only and the client everything.");
        Require(Shielded(onOverlay[1]) && Shielded(onOverlay[2]), "A claimed press stays away from the Scene.");

        // A press the Scene got, dragged over the overlay: the Scene keeps it until the release; then the overlay may
        // claim again.
        const auto drag = Feed({{false, Button::Pressed}, {true, Button::Held}, {true, Button::Held},
                                {true, Button::Released}, {true, Button::Up}});
        Require(drag[0].sceneClicked && drag[0].scenePointerInside, "An unclaimed press reaches the Scene.");
        Require(!drag[1].asked && !drag[2].asked, "The overlay is not asked while the Scene's press is held.");
        Require(drag[1].sceneButtonDown && drag[2].sceneButtonDown && drag[2].scenePointerInside,
                "The Scene's drag keeps going over the overlay.");
        Require(!drag[3].asked && drag[3].scenePointerInside, "The release of the Scene's press is the Scene's.");
        Require(drag[4].asked && Shielded(drag[4]) && drag[4].sceneKey, "After the release the overlay claims again.");

        // The window comes back in front while the pointer rests on the overlay: the Scene still hears it.
        const auto front = Feed({{true, Button::Up, true}, {false, Button::Up, true}, {true, Button::Up, false}});
        Require(Shielded(front[0]) && front[0].sceneCameToFront, "A claimed Update still tells the Scene the window came to the front.");
        Require(front[1].sceneCameToFront && !front[2].sceneCameToFront, "Every Update passes cameToFront on as it is.");
        // Behind another program's window: the Scene is told on a claimed Update and on a plain one.
        const auto behind = Feed({{true, Button::Up, false, true}, {false, Button::Up, false, true}, {false, Button::Up, true, false}});
        Require(Shielded(behind[0]) && behind[0].sceneInBackground && behind[1].sceneInBackground,
                "A Scene is told that the window is in the background, claimed or not.");
        Require(!behind[2].sceneInBackground && behind[2].sceneCameToFront, "Back in front, the Scene is told so.");
        std::cout << "Pointer claim: a claimed Update reaches the Scene without the pointer, a press that began on the "
                     "Scene stays the Scene's until released.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Pointer claim failed: " << error.what() << '\n';
        return 1;
    }
}

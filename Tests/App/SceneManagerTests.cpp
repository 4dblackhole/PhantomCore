#include "SceneManagerTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <iostream>
#include <stdexcept>

using namespace PhantomCore;

// The services carry the live size query, never a copy of the size taken at Initialize.
template <typename Services>
constexpr bool HoldsSizeCopy = requires(const Services &services) { services.windowWidth; } ||
                               requires(const Services &services) { services.windowHeight; };
static_assert(!HoldsSizeCopy<EngineServices>);

namespace
{
    enum class Phase { Initialize, Begin, Resize, UpdateReturned, End, Shutdown, Destroy };

    struct Event final
    {
        char scene;
        Phase phase;
        bool operator==(const Event&) const = default;
    };

    void Require(bool condition, const char* message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    struct Trace final
    {
        void Record(char scene, Phase phase) noexcept
        {
            if (count < events.size())
                events[count] = {scene, phase};
            ++count;
        }

        void Expect(std::initializer_list<Event> expected, const char* message)
        {
            Require(count == expected.size() && count <= events.size() &&
                        std::equal(expected.begin(), expected.end(), events.begin()), message);
            count = 0;
        }

        std::array<Event, 16> events{};
        std::size_t count{};
    };

    class ProbeScene final : public GameScene
    {
    public:
        ProbeScene(Trace& trace, char id, std::string_view next) : trace_(trace), id_(id), next_(next) {}
        ~ProbeScene() override { trace_.Record(id_, Phase::Destroy); }
        void Initialize(const EngineServices&) override { trace_.Record(id_, Phase::Initialize); }
        void BeginScene() override { trace_.Record(id_, Phase::Begin); }
        void OnResize(std::uint32_t, std::uint32_t) override { trace_.Record(id_, Phase::Resize); }
        void EndScene() noexcept override { trace_.Record(id_, Phase::End); }
        void Shutdown() noexcept override { trace_.Record(id_, Phase::Shutdown); }
        void Render(const RenderContext&) override {}

        void Update(const UpdateContext&, SceneManager& scenes) override
        {
            Require(scenes.ChangeScene(next_), "The active Scene must be able to request a transition.");
            Require(scenes.CurrentScene() == this, "A transition must leave the caller active until Update returns.");
            trace_.Record(id_, Phase::UpdateReturned);
        }

    private:
        Trace& trace_;
        char id_;
        std::string_view next_;
    };

    void CheckSceneLifecycle(const EngineServices& services)
    {
        using enum Phase;
        Trace trace;
        SceneManager scenes;
        scenes.Initialize(services);
        Require(scenes.RegisterScene("A", SceneRetention::KeepAlive,
                    [&] { return std::make_unique<ProbeScene>(trace, 'A', "B"); }), "Register retained Scene.");
        Require(scenes.RegisterScene("B", SceneRetention::DestroyOnExit,
                    [&] { return std::make_unique<ProbeScene>(trace, 'B', "A"); }), "Register transient Scene.");
        trace.Expect({}, "Registration must defer construction.");
        Require(scenes.Start("A"), "Start retained Scene.");
        trace.Expect({{'A', Initialize}, {'A', Begin}, {'A', Resize}}, "Initial activation order.");

        const InputState input;
        const UpdateContext context{0, 0, 0, input, services.audio, {}};
        for (int visit = 0; visit < 2; ++visit)
        {
            Require(scenes.Update(context) && scenes.CurrentSceneId() == "B", "Enter transient Scene.");
            trace.Expect({{'A', UpdateReturned}, {'B', Initialize}, {'A', End}, {'B', Begin}, {'B', Resize}},
                         "Prepare each new transient Scene after Update and before ending the retained Scene.");
            Require(scenes.Update(context) && scenes.CurrentSceneId() == "A", "Return to retained Scene.");
            trace.Expect({{'B', UpdateReturned}, {'B', End}, {'B', Shutdown}, {'B', Destroy}, {'A', Begin}, {'A', Resize}},
                         "Destroy the transient Scene on exit and reactivate the retained Scene without reinitializing it.");
        }

        scenes.Shutdown();
        trace.Expect({{'A', End}, {'A', Shutdown}, {'A', Destroy}}, "Shutdown releases the retained Scene once.");
    }

    // Records the window size a Scene sees when it is made and when it is entered.
    class SizeScene final : public GameScene
    {
    public:
        explicit SizeScene(WindowResolution& made, WindowResolution& entered) : made_(made), entered_(entered) {}
        void Initialize(const EngineServices& services) override { made_ = services.window.ClientSize(); }
        void OnResize(std::uint32_t width, std::uint32_t height) override { entered_ = {width, height}; }
        void Update(const UpdateContext&, SceneManager&) override {}
        void Render(const RenderContext&) override {}

    private:
        WindowResolution& made_;
        WindowResolution& entered_;
    };

    // A resolution change while one Scene is active: a Scene made or entered later sees the new size from the live
    // query, both a DestroyOnExit Scene and a KeepAlive Scene made for the first time.
    void CheckLiveWindowSize(const EngineServices& services)
    {
        FixedWindowSize size{{1280, 720}};
        const EngineServices sized{services.meshRendering, services.textRendering, services.visual2DRendering,
                                   services.audio, size};
        std::array<WindowResolution, 3> made{}, entered{};
        SceneManager scenes;
        scenes.Initialize(sized);
        Require(scenes.RegisterScene("A", SceneRetention::KeepAlive,
                    [&] { return std::make_unique<SizeScene>(made[0], entered[0]); }), "Register the first Scene.");
        Require(scenes.RegisterScene("B", SceneRetention::DestroyOnExit,
                    [&] { return std::make_unique<SizeScene>(made[1], entered[1]); }), "Register a transient Scene.");
        Require(scenes.RegisterScene("C", SceneRetention::KeepAlive,
                    [&] { return std::make_unique<SizeScene>(made[2], entered[2]); }), "Register a later Scene.");
        Require(scenes.Start("A"), "Start the first Scene.");
        Require(made[0] == WindowResolution{1280, 720} && entered[0] == WindowResolution{1280, 720},
                "The first Scene sees the start size.");
        const InputState input;
        const UpdateContext context{0, 0, 0, input, services.audio, {}};
        size.SetClientSize({1920, 1080});
        scenes.OnResize(1920, 1080);
        Require(scenes.ChangeScene("B") && scenes.Update(context), "Enter the transient Scene.");
        Require(made[1] == WindowResolution{1920, 1080} && entered[1] == WindowResolution{1920, 1080},
                "A Scene made after a resolution change sees the new size at Initialize and on entry.");
        size.SetClientSize({800, 600});
        scenes.OnResize(800, 600);
        Require(scenes.ChangeScene("C") && scenes.Update(context), "Enter the later KeepAlive Scene.");
        Require(made[2] == WindowResolution{800, 600} && entered[2] == WindowResolution{800, 600},
                "A KeepAlive Scene made for the first time sees the size of its entry.");
        size.SetClientSize({1600, 900});
        Require(scenes.ChangeScene("A") && scenes.Update(context), "Return to the first Scene.");
        Require(made[0] == WindowResolution{1280, 720} && entered[0] == WindowResolution{1600, 900},
                "A Scene entered again is told the window's size now, even without a resize notice.");
        // Like a window's, the size is never empty (a Canvas cannot take one): an empty size is refused.
        Require(!size.SetClientSize({1600, 0}) && !size.SetClientSize({0, 900}) &&
                    size.ClientSize() == WindowResolution{1600, 900},
                "An empty size is refused and the last one kept.");
        bool emptyRefused = false;
        try
        {
            static_cast<void>(FixedWindowSize{{0, 720}});
        }
        catch (const std::invalid_argument&)
        {
            emptyRefused = true;
        }
        Require(emptyRefused, "A fixed window size cannot start empty.");
        scenes.Shutdown();
    }

    class SceneTestClient final : public IGameClient
    {
    public:
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices& services) override
        {
            try
            {
                CheckSceneLifecycle(services);
                CheckLiveWindowSize(services);
            }
            catch (const std::exception& error)
            {
                std::cerr << "Scene lifecycle failed: " << error.what() << '\n';
                throw;
            }
        }
        bool Update(const UpdateContext&) override { return false; }
        void Render(const RenderContext&) override {}
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}
    };
}

int TestSceneManager()
{
    const int result = Run(std::make_unique<SceneTestClient>());
    if (result == 0)
        std::cout << "Scene lifecycle: deferred transitions, retention and shutdown passed.\n";
    return result;
}

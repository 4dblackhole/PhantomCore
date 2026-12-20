#pragma once

#include "Scene/GameScene.h"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>

// Scene lifetime is a route-registration policy, not a decision made by
// the Scene object itself.
namespace PhantomCore
{
enum class SceneRetention : std::uint8_t
{
    // Construct on first entry, then retain and reuse the same object.
    KeepAlive,

    // Construct on every entry, then shut down and destroy on exit.
    DestroyOnExit,
};

// Owns all registered Scene factories and the objects created from them.
// Every transition is applied after Update returns, so an active Scene is
// never ended or destroyed from inside one of its own member functions.
class SceneManager final
{
public:
    using SceneFactory =
        std::function<std::unique_ptr<GameScene>()>;

    SceneManager() = default;
    ~SceneManager();

    SceneManager(const SceneManager&) = delete;
    SceneManager& operator=(const SceneManager&) = delete;

    void Initialize(const EngineServices& services);

    // Registers one route and its lifetime policy. Registration does not
    // create the Scene; creation is deferred until the route is entered.
    [[nodiscard]] bool RegisterScene(
        std::string sceneId,
        SceneRetention retention,
        SceneFactory factory);

    // Constructor arguments are copied into the factory because a
    // DestroyOnExit Scene may need to be constructed more than once.
    template <typename SceneType, typename... Arguments>
        requires std::derived_from<SceneType, GameScene> &&
            (std::copy_constructible<
                std::decay_t<Arguments>> && ...)
    [[nodiscard]] bool RegisterScene(
        std::string sceneId,
        const SceneRetention retention,
        Arguments&&... arguments)
    {
        auto constructorArguments =
            std::tuple<std::decay_t<Arguments>...>(
                std::forward<Arguments>(arguments)...);

        SceneFactory factory =
            [constructorArguments =
                 std::move(constructorArguments)]()
                -> std::unique_ptr<GameScene>
            {
                return std::apply(
                    [](const auto&... values)
                        -> std::unique_ptr<GameScene>
                    {
                        return std::make_unique<SceneType>(values...);
                    },
                    constructorArguments);
            };

        return RegisterScene(
            std::move(sceneId),
            retention,
            std::move(factory));
    }

    // Start is immediate and is intended only for Client initialization.
    // It creates the initial Scene if needed, then calls BeginScene and
    // the initial OnResize.
    [[nodiscard]] bool Start(std::string_view sceneId);

    // All Scene changes use the same ID-based, deferred route operation.
    [[nodiscard]] bool ChangeScene(std::string_view sceneId);

    void Quit() noexcept;

    [[nodiscard]] bool Update(const UpdateContext& context);
    void Render(const RenderContext& context);
    void OnResize(std::uint32_t width, std::uint32_t height);
    void Shutdown() noexcept;

    // ContainsScene reports whether an ID is registered, even if its
    // lazily created object does not exist yet.
    [[nodiscard]] bool ContainsScene(std::string_view sceneId) const;
    [[nodiscard]] std::string_view CurrentSceneId() const noexcept;
    // A const manager lends its scene read-only; changing the scene needs a non-const manager.
    [[nodiscard]] GameScene* CurrentScene() noexcept;
    [[nodiscard]] const GameScene* CurrentScene() const noexcept;
    [[nodiscard]] bool IsCurrentSceneTransient() const noexcept;

private:
    struct RegisteredScene final
    {
        SceneRetention retention{SceneRetention::KeepAlive};
        SceneFactory factory;
        std::unique_ptr<GameScene> retainedScene;
    };

    // A transition asked for during Update; it is applied after Update returns.
    struct PendingChange final
    {
        std::string sceneId;
    };
    struct PendingQuit final
    {
    };
    using PendingAction = std::variant<PendingChange, PendingQuit>;

    // Lets registrations_ be searched with a string_view, without building a std::string.
    struct SceneIdHash final
    {
        using is_transparent = void;
        [[nodiscard]] std::size_t operator()(const std::string_view sceneId) const noexcept
        {
            return std::hash<std::string_view>{}(sceneId);
        }
    };

    [[nodiscard]] RegisteredScene* FindRegistration(
        std::string_view sceneId);
    [[nodiscard]] const RegisteredScene* FindRegistration(
        std::string_view sceneId) const;
    [[nodiscard]] std::unique_ptr<GameScene> CreateScene(
        const RegisteredScene& registration) const;
    [[nodiscard]] GameScene* PrepareScene(
        RegisteredScene& registration,
        std::unique_ptr<GameScene>& transientScene);
    [[nodiscard]] bool ApplyPendingAction();
    void ApplyQuit();
    void ApplySceneChange(std::string nextSceneId);
    void ActivateScene(GameScene& scene, std::string sceneId);
    void EndCurrentScene();
    void DestroyActiveTransientScene() noexcept;

    // Borrowed from Run, which keeps the services valid from Initialize through the start of Shutdown
    // (EngineServices contract). CreateScene and ActivateScene (the window size) read it; Shutdown clears it.
    Borrowed<const EngineServices> services_;
    std::unordered_map<std::string, RegisteredScene, SceneIdHash, std::equal_to<>> registrations_;
    std::unique_ptr<GameScene> transientScene_;
    // A Scene this manager owns (a retainedScene or transientScene_); cleared before that Scene is destroyed. After the
    // owners above, so that it goes first if the manager does.
    Borrowed<GameScene> currentScene_;
    std::string currentSceneId_;
    std::optional<PendingAction> pendingAction_;
    bool initialized_{};
    bool started_{};
};

} // namespace PhantomCore

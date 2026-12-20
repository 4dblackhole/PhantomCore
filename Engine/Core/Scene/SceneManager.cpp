#include "Scene/SceneManager.h"
#include "Contract/ContractFailure.h"
#include "System/ScopeGuard.h"


namespace PhantomCore
{
SceneManager::~SceneManager()
{
    Shutdown();
}

void SceneManager::Initialize(const EngineServices& services)
{
    if (initialized_)
        FailContract("SceneManager is already initialized.");

    services_ = &services;
    initialized_ = true;
}

bool SceneManager::RegisterScene(
    std::string sceneId,
    const SceneRetention retention,
    SceneFactory factory)
{
    if (!initialized_)
        FailContract("SceneManager must be initialized before registering scenes.");
    if (started_ || sceneId.empty() || !factory)
    {
        return false;
    }
    if (registrations_.contains(sceneId))
    {
        return false;
    }

    return registrations_.emplace(
        std::move(sceneId),
        RegisteredScene{retention, std::move(factory), nullptr})
        .second;
}

bool SceneManager::Start(const std::string_view sceneId)
{
    if (!initialized_)
        FailContract("SceneManager must be initialized before it is started.");
    if (started_)
    {
        return false;
    }

    RegisteredScene* registration = FindRegistration(sceneId);
    if (registration == nullptr)
    {
        return false;
    }

    std::unique_ptr<GameScene> nextTransientScene;
    GameScene* scene = PrepareScene(
        *registration,
        nextTransientScene);
    if (scene == nullptr)
    {
        return false;
    }

    if (registration->retention == SceneRetention::DestroyOnExit)
    {
        transientScene_ = std::move(nextTransientScene);
        scene = transientScene_.get();
    }

    started_ = true;
    // Start is the only immediate transition; it happens before the
    // Client enters its first Update.
    ActivateScene(*scene, std::string(sceneId));
    return true;
}

bool SceneManager::ChangeScene(const std::string_view sceneId)
{
    if (!started_ || pendingAction_.has_value() ||
        FindRegistration(sceneId) == nullptr)
    {
        return false;
    }

    if (sceneId == currentSceneId_)
    {
        return true;
    }

    pendingAction_ = PendingChange{std::string(sceneId)};
    return true;
}

void SceneManager::Quit() noexcept
{
    if (started_)
    {
        pendingAction_ = PendingQuit{};
    }
}

bool SceneManager::Update(const UpdateContext& context)
{
    if (!started_ || currentScene_ == nullptr)
    {
        return false;
    }

    currentScene_->Update(context, *this);
    // A Scene may request ChangeScene or Quit above. Apply it only after
    // Update returns, so currentScene_ cannot be destroyed mid-call.
    return ApplyPendingAction();
}

void SceneManager::Render(const RenderContext& context)
{
    if (started_ && currentScene_ != nullptr)
    {
        currentScene_->Render(context);
    }
}

void SceneManager::OnResize(
    const std::uint32_t width,
    const std::uint32_t height)
{
    if (started_ && currentScene_ != nullptr)
    {
        currentScene_->OnResize(width, height);
    }
}

void SceneManager::Shutdown() noexcept
{
    if (!initialized_)
    {
        return;
    }

    if (started_ && currentScene_ != nullptr)
    {
        EndCurrentScene();
    }

    currentScene_ = nullptr;
    currentSceneId_.clear();
    pendingAction_.reset();
    started_ = false;

    // Normal engine shutdown waits for the GPU before reaching this
    // function. Submitted mesh/material handles are also retained by
    // their renderer frame resources during ordinary Scene transitions.
    DestroyActiveTransientScene();

    for (auto& [sceneId, registration] : registrations_)
    {
        static_cast<void>(sceneId);
        if (registration.retainedScene != nullptr)
        {
            registration.retainedScene->Shutdown();
            registration.retainedScene.reset();
        }
    }
    registrations_.clear();

    services_ = nullptr;
    initialized_ = false;
}

bool SceneManager::ContainsScene(const std::string_view sceneId) const
{
    return FindRegistration(sceneId) != nullptr;
}

std::string_view SceneManager::CurrentSceneId() const noexcept
{
    return currentSceneId_;
}

GameScene* SceneManager::CurrentScene() noexcept
{
    return currentScene_;
}

const GameScene* SceneManager::CurrentScene() const noexcept
{
    return currentScene_;
}

bool SceneManager::IsCurrentSceneTransient() const noexcept
{
    return transientScene_ != nullptr &&
        currentScene_ == transientScene_.get();
}

SceneManager::RegisteredScene* SceneManager::FindRegistration(
    const std::string_view sceneId)
{
    const auto iterator = registrations_.find(sceneId);
    return iterator != registrations_.end() ? &iterator->second : nullptr;
}

const SceneManager::RegisteredScene* SceneManager::FindRegistration(
    const std::string_view sceneId) const
{
    const auto iterator = registrations_.find(sceneId);
    return iterator != registrations_.end() ? &iterator->second : nullptr;
}

std::unique_ptr<GameScene> SceneManager::CreateScene(
    const RegisteredScene& registration) const
{
    // RegisterScene refused an empty factory and Initialize set the services before anything is created.
    if (services_ == nullptr || !registration.factory)
        FailContract("A registered Scene cannot be created without services and a factory.");

    std::unique_ptr<GameScene> scene = registration.factory();
    if (scene == nullptr)
        FailContract("A registered Scene factory returned null.");

    // A Scene whose start failed is shut down, then the real error goes on.
    ScopeGuard shutDownAfterFailure{[&scene]() noexcept { scene->Shutdown(); }};
    scene->Initialize(*services_);
    shutDownAfterFailure.Dismiss();
    return scene;
}

GameScene* SceneManager::PrepareScene(
    RegisteredScene& registration,
    std::unique_ptr<GameScene>& transientScene)
{
    if (registration.retention == SceneRetention::KeepAlive)
    {
        if (registration.retainedScene == nullptr)
        {
            registration.retainedScene = CreateScene(registration);
        }
        return registration.retainedScene.get();
    }

    transientScene = CreateScene(registration);
    return transientScene.get();
}

bool SceneManager::ApplyPendingAction()
{
    if (!pendingAction_.has_value())
    {
        return true;
    }
    if (const PendingChange* change = std::get_if<PendingChange>(&*pendingAction_))
    {
        // Passed as a copy: the request stays pending, unchanged, if creating the target throws.
        ApplySceneChange(change->sceneId);
        return true;
    }
    ApplyQuit();
    return false;
}

void SceneManager::ApplyQuit()
{
    EndCurrentScene();
    currentScene_ = nullptr;
    currentSceneId_.clear();
    pendingAction_.reset();
    started_ = false;
}

void SceneManager::ApplySceneChange(std::string nextSceneId)
{
    RegisteredScene* registration = FindRegistration(nextSceneId);
    if (registration == nullptr)
    {
        pendingAction_.reset();
        return;
    }

    // Prepare the target before ending the active Scene. If creation
    // fails, the old Scene remains active and owns all of its state.
    std::unique_ptr<GameScene> nextTransientScene;
    GameScene* nextScene = PrepareScene(
        *registration,
        nextTransientScene);
    pendingAction_.reset();

    EndCurrentScene();
    DestroyActiveTransientScene();

    if (registration->retention ==
        SceneRetention::DestroyOnExit)
    {
        transientScene_ = std::move(nextTransientScene);
        nextScene = transientScene_.get();
    }

    ActivateScene(*nextScene, std::move(nextSceneId));
}

void SceneManager::ActivateScene(
    GameScene& scene,
    std::string sceneId)
{
    currentScene_ = &scene;
    currentSceneId_ = std::move(sceneId);
    currentScene_->BeginScene();
    // The window's size now, also when it changed while another Scene was active.
    const WindowResolution size = services_->window.ClientSize();
    currentScene_->OnResize(size.width, size.height);
}

void SceneManager::EndCurrentScene()
{
    if (currentScene_ != nullptr)
    {
        currentScene_->EndScene();
    }
}

void SceneManager::DestroyActiveTransientScene() noexcept
{
    if (transientScene_ == nullptr)
    {
        return;
    }

    if (currentScene_ == transientScene_.get())
    {
        currentScene_ = nullptr;
    }
    transientScene_->Shutdown();
    transientScene_.reset();
}

} // namespace PhantomCore

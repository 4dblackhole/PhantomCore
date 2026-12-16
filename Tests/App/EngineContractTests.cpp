#include "EngineContractTests.h"
#include "ContractCases.h"
#include "PhantomCore.h"

#include <Windows.h>
#include <objbase.h>

#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace PhantomCore;

namespace
{
    class QuietObserver final : public IBackgroundWorkObserver
    {
    public:
        void OnBackgroundWork(const BackgroundWorkEvent &) noexcept override {}
    };

    // A game whose start goes wrong in the way `factory` and InitialSceneId say.
    class BrokenStartClient final : public SceneGameClient
    {
    public:
        explicit BrokenStartClient(SceneManager::SceneFactory factory) : factory_(std::move(factory)) {}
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
        void RegisterScenes(SceneManager &scenes) override
        {
            if (factory_)
                static_cast<void>(scenes.RegisterScene("Start", SceneRetention::KeepAlive, factory_));
        }
        [[nodiscard]] std::string_view InitialSceneId() const noexcept override { return "Start"; }

    private:
        SceneManager::SceneFactory factory_;
    };

    struct Violation
    {
        std::string_view kind;
        std::string_view report; // What FailContract was told.
    };

    constexpr Violation Violations[] = {
        {"fixed-size-empty", "A window client size is never empty."},
        {"second-observation", "Another background work observation exists."},
        {"second-crash-dump", "A CrashDumpService already exists in this process."},
        {"second-watch", "Only one ThrownExceptionWatch can exist at a time."},
        {"register-before-initialize", "SceneManager must be initialized before registering scenes."},
        {"start-before-initialize", "SceneManager must be initialized before it is started."},
        {"initial-scene-missing", "The initial game scene is not registered."},
        {"factory-null", "A registered Scene factory returned null."},
        {"com-model-changed", "The current thread already uses an incompatible COM apartment model."},
    };

    // Where the second-crash-dump child keeps its dumps; the parent removes it.
    [[nodiscard]] std::filesystem::path DumpFolder()
    {
        return std::filesystem::temp_directory_path() / "phantomcore-engine-contract-dumps";
    }
    // Breaks the contract `kind` names in this process and returns what Run (or 0) gave when it did not end.
    int Break(const std::string_view kind)
    {
        if (kind == "fixed-size-empty")
            static_cast<void>(FixedWindowSize{{0, 720}});
        QuietObserver observer;
        if (kind == "second-observation")
        {
            const BackgroundWorkObservation first(observer);
            const BackgroundWorkObservation second(observer);
        }
        if (kind == "second-crash-dump")
        {
            const auto first = CrashDumpService::Start(DumpFolder(), L"contract", 1, nullptr);
            if (!std::holds_alternative<CrashDumpService>(first))
                return 2; // The first service could not start here: nothing to check.
            static_cast<void>(CrashDumpService::Start(DumpFolder(), L"contract", 1, nullptr));
        }
        if (kind == "second-watch")
        {
            const ThrownExceptionWatch first;
            const ThrownExceptionWatch second;
        }
        if (kind == "com-model-changed")
        {
            const ComApartment single(COINIT_APARTMENTTHREADED);
            const ComApartment multi(COINIT_MULTITHREADED);
        }
        SceneManager scenes;
        const SceneManager::SceneFactory none;
        if (kind == "register-before-initialize")
            static_cast<void>(scenes.RegisterScene("Start", SceneRetention::KeepAlive, none));
        if (kind == "start-before-initialize")
            static_cast<void>(scenes.Start("Start"));
        if (kind == "initial-scene-missing")
            return Run(std::make_unique<BrokenStartClient>(none));
        if (kind == "factory-null")
            return Run(std::make_unique<BrokenStartClient>([] { return std::unique_ptr<GameScene>{}; }));
        return 0;
    }

    [[nodiscard]] std::vector<ContractCase> MakeCases()
    {
        std::vector<ContractCase> cases;
        for (const Violation &violation : Violations)
            cases.emplace_back(std::string(violation.kind), violation.report, [kind = violation.kind] { return Break(kind); });
        return cases;
    }
} // namespace

std::span<const ContractCase> EngineContractCases()
{
    static const std::vector<ContractCase> cases = MakeCases();
    return cases;
}

int TestEngineContracts()
{
    const bool passed = BreaksEveryContract(EngineContractCases(), "Engine contracts");
    std::error_code ignored;
    std::filesystem::remove_all(DumpFolder(), ignored);
    return passed ? 0 : 1;
}

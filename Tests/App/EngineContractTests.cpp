#include "EngineContractTests.h"
#include "ChildProcess.h"
#include "PhantomCore.h"

#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

using namespace PhantomCore;

namespace
{
    // std::terminate ends an automated run through abort(): exit code 3, no window (ReportTestFailuresWithoutWindows).
    constexpr unsigned long AbortExitCode = 3;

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
    };

    // Where the second-crash-dump child keeps its dumps; the parent removes it.
    [[nodiscard]] std::filesystem::path DumpFolder()
    {
        return std::filesystem::temp_directory_path() / "phantomcore-engine-contract-dumps";
    }

    bool Check(const bool condition, const std::string &message)
    {
        if (!condition)
            std::cerr << "Engine contract test failed: " << message << '\n';
        return condition;
    }
} // namespace

int RunEngineContractViolation(const std::string_view kind)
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

int TestEngineContracts()
{
    bool passed = true;
    for (const Violation &violation : Violations)
    {
        const std::string kind(violation.kind);
        const auto child = RunThisExecutable("--contract-violation", violation.kind);
        if (!Check(child.has_value(), kind + ": the child did not run or did not end in time."))
        {
            passed = false;
            continue;
        }
        const std::string expected = "contract failed: " + std::string(violation.report) + " at ";
        passed = Check(child->exitCode == AbortExitCode, kind + ": exit code " + std::to_string(child->exitCode)) && passed;
        passed = Check(child->output.find(expected) != std::string::npos, kind + ": the report: " + child->output) && passed;
    }
    std::error_code ignored;
    std::filesystem::remove_all(DumpFolder(), ignored);
    // After the broken ones, a child that keeps every contract ends cleanly and reports nothing.
    const auto kept = RunThisExecutable("--contract-violation", "none");
    passed = Check(kept && kept->exitCode == 0 && kept->output.empty(), "a child that keeps every contract ends cleanly.") && passed;
    if (passed)
        std::cout << "Engine contracts: " << std::size(Violations)
                  << " broken contracts end with exit code 3 and their report; a clean child after them passes.\n";
    return passed ? 0 : 1;
}

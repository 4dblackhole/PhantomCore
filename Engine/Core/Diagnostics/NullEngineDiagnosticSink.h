#pragma once

#include "Diagnostics/EngineDiagnostics.h"

#include <string_view>

namespace PhantomCore
{
// The sink the engine reports to when the Client gives none (EngineDiagnosticsConfig::sink is null): every report goes
// nowhere and a fatal error is left to the engine's own dialog. Engine::Run and D3D12Renderer each own one by value and
// lend it only to what they own, so their borrowers hold a reference instead of checking for null.
class NullEngineDiagnosticSink final : public IEngineDiagnosticSink
{
public:
    void OnEngineRecord(std::string_view) noexcept override {}
    void OnGraphicsDeviceLost(const GraphicsDeviceLossReport&) noexcept override {}
    [[nodiscard]] FatalErrorPresentation OnFatalError(std::string_view) noexcept override
    {
        return FatalErrorPresentation::EngineDialog;
    }
    void OnMainLoopStalled(const MainLoopStallReport&) noexcept override {}
    void OnMainLoopResumed(double) noexcept override {}
};
} // namespace PhantomCore

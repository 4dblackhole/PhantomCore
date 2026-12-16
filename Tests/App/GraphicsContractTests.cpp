#include "GraphicsContractTests.h"
#include "ChildProcess.h"
#include "TextBoundaryTests.h"
#include "TextureLifetimeTests.h"
#include "PhantomCore.h"

#include <iostream>
#include <string>

using namespace PhantomCore;

namespace
{
    // std::terminate ends an automated run through abort(): exit code 3, no window (ReportTestFailuresWithoutWindows).
    constexpr unsigned long AbortExitCode = 3;
} // namespace

int RunGraphicsContractViolation(const std::string_view kind)
{
    if (kind.starts_with("texture-"))
        return RunTextureContractViolation(kind);
    if (kind.starts_with("text:"))
        return RunTextContractViolation(kind.substr(5));
    // A RenderContext that no open frame made.
    if (kind == "read-image")
        static_cast<void>(RenderContext{}.ReadImage());
    else if (kind == "save-image")
        static_cast<void>(RenderContext{}.SaveImageFile("never.png"));
    return 0;
}

bool BreaksGraphicsContract(const std::string_view kind, const std::string_view what)
{
    const auto child = RunThisExecutable("--graphics-contract", kind);
    const bool ended = child && child->exitCode == AbortExitCode;
    const bool reported = child && child->output.find("contract failed: " + std::string(what)) != std::string::npos;
    if (!ended || !reported)
        std::cerr << "Graphics contract '" << kind << "' did not end with its report: "
                  << (child ? child->output : std::string("the child did not run")) << '\n';
    return ended && reported;
}

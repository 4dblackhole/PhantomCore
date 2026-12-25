#include "GraphicsContractTests.h"
#include "TextBoundaryTests.h"
#include "TextureLifetimeTests.h"
#include "VideoExportTests.h"
#include "PhantomCore.h"

#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr std::string_view InactiveContext = "A frame image request requires an active engine RenderContext.";

    [[nodiscard]] std::vector<ContractCase> MakeCases()
    {
        std::vector<ContractCase> cases;
        // A RenderContext that no open frame made.
        cases.emplace_back("read-image", InactiveContext, [] { static_cast<void>(RenderContext{}.ReadImage()); });
        cases.emplace_back("save-image", InactiveContext, [] { static_cast<void>(RenderContext{}.SaveImageFile("never.png")); });
        for (const ContractCase &entry : TextureContractCases())
            cases.push_back(entry);
        for (const ContractCase &entry : TextContractCases())
            cases.push_back(entry);
        for (const ContractCase &entry : VideoContractCases())
            cases.push_back(entry);
        return cases;
    }
} // namespace

std::span<const ContractCase> GraphicsContractCases()
{
    static const std::vector<ContractCase> cases = MakeCases();
    return cases;
}

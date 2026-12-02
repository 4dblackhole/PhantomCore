#pragma once
#include "PhantomCore.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

// Text loads far past anything a game shows (see StressClientMain.cpp for the kinds).
struct TextStressOptions
{
    std::string kind;
    // text-pages: the glyph atlas pages asked for at the peak. text-mass: the glyphs drawn in one frame at the peak.
    std::size_t peak{};
    double seconds{};
    std::uint32_t width{}, height{};
    PhantomCore::RenderRateMode rate{PhantomCore::RenderRateMode::DisplayDouble};
    bool hidden{};
};

// What a run found, written by the client while it runs.
struct TextStressResult
{
    std::uint64_t frames{};
    double seconds{};
    // Frames whose reference text was compared with the first one, and how many differed.
    std::size_t compared{}, different{};
};

[[nodiscard]] bool IsTextStress(std::string_view kind);
// Both references and the sink must outlive the client. `log` takes one line of statistics a second.
[[nodiscard]] std::unique_ptr<PhantomCore::IGameClient> CreateTextStress(
    const TextStressOptions &options, TextStressResult &result, PhantomCore::IEngineDiagnosticSink &sink,
    std::function<void(std::string_view)> log);

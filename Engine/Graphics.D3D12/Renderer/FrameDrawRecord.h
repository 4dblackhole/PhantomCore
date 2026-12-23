#pragma once

// Renderer feature: what the last frames drew, kept for the report of a lost
// graphics device. A GPU page fault says only that some draw read memory that
// was not there; this record says which draws the frame had, which buffer each
// one read its instances from, and what the CPU had written there.
//
// It is off unless a run asks for GPU crash dumps, and then costs one small
// copy per draw. Recording happens on the render thread only.
//
// The same renderer-owned object is what the draw sites borrow for the rest of
// their per-frame bookkeeping: it counts the frame's draw calls (always, for
// PerformanceStatistics) and marks the GPU with each draw's number through the
// renderer's GpuCrashDumps.

#include "Renderer/FrameResources.h"
#include "Renderer/GpuCrashDumps.h"
#include "System/Borrowed.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace PhantomCore
{
namespace D3D12Detail
{
    enum class GpuCrashMarker : std::uint8_t;

    enum class RecordedDrawKind : std::uint8_t
    {
        Rectangles,
        Images,
        Text,
        Meshes,
    };

    // What a draw renders into: the back buffer, or a canvas rendered into a texture.
    struct RecordedTarget
    {
        bool screen{};
        std::uint32_t width{};
        std::uint32_t height{};
    };

    struct RecordedDraw
    {
        RecordedDrawKind kind{};
        // Empty when the draw site does not track its target (meshes, text).
        std::optional<RecordedTarget> target;
        std::uint32_t instances{};
        std::uint32_t instanceBytes{};
        // Where the vertex shader reads the instances: the GPU address of the
        // first one and the size of the whole buffer it lies in.
        std::uint64_t bufferAddress{};
        std::uint64_t bufferBytes{};
        // The first descriptor of the textures the draw may sample; empty when it samples none.
        std::optional<std::uint64_t> textureDescriptors;
        // What the CPU wrote for these instances; copied when the draw is recorded. May be empty.
        std::span<const std::byte> instanceData;
    };

    // The frame ring holds two frames; the record keeps more, so the notes show what led up to them.
    inline constexpr std::size_t RecordedFrames = 8;

    // Owned by D3D12Renderer, which lends it to the render features it creates (they never outlive it).
    class FrameDrawRecorder final
    {
    public:
        // Enabled: keeps the draw record. Counting and GPU markers do not depend on it.
        void Enable(bool enabled) noexcept;
        [[nodiscard]] bool Enabled() const noexcept { return enabled_; }
        // The crash dumps whose frame command list the draws are recorded into; null: no markers. Borrowed:
        // the renderer declares its GpuCrashDumps before this recorder, so they outlive it.
        void AttachCrashDumps(const GpuCrashDumps* crashDumps) noexcept
        {
            crashDumps_ = Borrowed<const GpuCrashDumps>(crashDumps);
        }

        // frameIndex is the frame ring slot: its buffers are the ones the frame's draws read.
        // Also starts the draw count from zero.
        void BeginFrame(std::uint32_t frameIndex, std::uint64_t renderIndex) noexcept;
        // What the frame draws into, and how far the GPU had come when the frame began: the last frame
        // fence value it had finished. A frame whose own fence is above that was not finished then.
        void DescribeTarget(std::optional<std::uint32_t> backBuffer, std::uint32_t width, std::uint32_t height,
            std::uint64_t finishedFence) noexcept;
        // The fence value signalled after this frame.
        void EndFrame(std::uint64_t fenceValue) noexcept;
        void Add(const RecordedDraw& draw) noexcept;
        // Something that happened to a GPU resource (created, grown, uploaded, retired). It is kept with
        // the frame begun last and with the draw it came before; one after the last draw happened after
        // that frame was recorded and before the next began. what must be a string literal.
        void Note(std::string_view what, std::uint64_t first, std::uint64_t second) noexcept;

        // Draw calls since BeginFrame, for PerformanceStatistics.
        [[nodiscard]] std::uint32_t DrawCalls() const noexcept { return drawCalls_; }
        void CountDraw() noexcept { ++drawCalls_; }
        // The GPU marker of the next draw: its number in the frame, as the record prints it.
        void MarkDraw() const noexcept;
        // A GPU marker for a step that is not a draw (a copy, for one).
        void MarkStep(GpuCrashMarker marker) const noexcept;

        // One line per frame and per draw, oldest frame first, and the copied
        // instance bytes of all draws in one block the lines point into.
        void Describe(std::vector<std::string>& lines, std::vector<std::uint8_t>& data) const;

    private:
        struct StoredDraw
        {
            RecordedDraw draw;
            std::size_t dataOffset{};
            std::size_t dataBytes{};
        };
        struct StoredNote
        {
            // A string literal (Note's what).
            std::string_view what;
            std::uint64_t first{};
            std::uint64_t second{};
            std::size_t beforeDraw{};
        };
        // What BeginFrame, DescribeTarget and EndFrame said about one frame.
        struct FrameHeader
        {
            std::uint64_t renderIndex{};
            std::uint32_t slot{};
            std::optional<std::uint32_t> backBuffer; // Empty for an off-screen frame.
            std::uint32_t width{};
            std::uint32_t height{};
            std::uint64_t finishedFence{};
            // Empty until the frame was submitted.
            std::optional<std::uint64_t> fence;
        };
        struct Frame
        {
            // Empty until BeginFrame records into this slot, and again after Enable.
            std::optional<FrameHeader> header;
            std::vector<StoredDraw> draws;
            std::vector<std::byte> data;
            std::vector<StoredNote> notes;
        };

        bool enabled_{};
        std::uint32_t current_{};
        std::array<Frame, RecordedFrames> frames_{};
        std::uint32_t drawCalls_{};
        Borrowed<const GpuCrashDumps> crashDumps_;
    };

    // The draw sites call these with the recorder their renderer lent them. A backend built without a
    // renderer (some tests) has none: then nothing is marked, counted or recorded.
    //
    // Just before the draw call: marks the GPU with the draw's number, so a dump names the draw the GPU
    // had reached and not only the pass.
    inline void MarkGpuDraw(const FrameDrawRecorder* const recorder) noexcept
    {
        if (recorder != nullptr)
            recorder->MarkDraw();
    }

    inline void MarkGpuStep(const FrameDrawRecorder* const recorder, const GpuCrashMarker marker) noexcept
    {
        if (recorder != nullptr)
            recorder->MarkStep(marker);
    }

    // Just after the draw call.
    inline void CountDraw(FrameDrawRecorder* const recorder) noexcept
    {
        if (recorder != nullptr)
            recorder->CountDraw();
    }

    // Next to the draw call: keeps it in the record when that is on.
    inline void RecordDraw(FrameDrawRecorder* const recorder, const RecordedDraw& draw) noexcept
    {
        if (recorder != nullptr && recorder->Enabled())
            recorder->Add(draw);
    }

    // What each number means is part of the text, for example "text instance page created (bytes, address)".
    inline void RecordFrameNote(FrameDrawRecorder* const recorder, const std::string_view what,
        const std::uint64_t first = 0, const std::uint64_t second = 0) noexcept
    {
        if (recorder != nullptr && recorder->Enabled())
            recorder->Note(what, first, second);
    }
}

} // namespace PhantomCore

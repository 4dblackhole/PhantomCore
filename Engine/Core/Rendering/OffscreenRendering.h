#pragma once

#include "Rendering/ImageReadback.h"
#include "Rendering/RenderContext.h"
#include "System/Borrowed.h"
#include "Window/WindowControl.h"

#include <cstdint>
#include <functional>
#include <future>

namespace PhantomCore
{
// The readback buffers of the images RenderImage gives, for diagnostics.
struct OffscreenImageBuffers final
{
    // With an image that is still held or still drawn.
    std::uint32_t held{};
    // Waiting for the next frame.
    std::uint32_t idle{};
    // Made since the engine started.
    std::uint64_t made{};
};

// Draws frames into a picture of their own instead of the window: the same passes, so the pixels are those a window of
// that size would show. EngineServices::offscreen lends it. For pictures nobody watches being made, such as the frames
// of a video file; it goes on while the window is minimized. Calls belong to the game-loop thread.
class IOffscreenRenderer
{
public:
    // Image buffers kept idle at most; one more that comes back is released.
    static constexpr std::uint32_t MaxIdleImageBuffers = 16;

    virtual ~IOffscreenRenderer() = default;

    // Runs draw once with the RenderContext of a new frame of this size (as IGameClient::Render gets the window's) and
    // submits it. Call it outside Render, where no frame is open. An empty size, or one past the largest texture, is a
    // broken contract. The image completes like RenderContext::ReadImage's: at a later frame, the window's or one drawn
    // here, or at Finish. Consecutive frames of one size share a target, which stays until Finish.
    // The image is read in the buffer the GPU copied it to (FrameImage): a frame takes a buffer no image holds and
    // makes one only when there is none, so let an image go once it is read. A caller that draws faster than its
    // images are read waits before the next frame, as VideoFileWriter::TakesFrame tells.
    [[nodiscard]] virtual std::shared_future<FrameImage> RenderImage(
        WindowResolution size, const ClearColor& clearColor, const std::function<void(const RenderContext&)>& draw) = 0;
    // Waits for the GPU, completes every image asked for and lets the target and the idle image buffers go: the end of
    // a series of frames. A buffer whose image is let go later is not kept either.
    virtual void Finish() = 0;
    [[nodiscard]] virtual OffscreenImageBuffers ImageBuffers() const noexcept = 0;

    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept { return borrows_; }

private:
    // In the interface, so every implementation lends itself; checked after the implementation's members are gone.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

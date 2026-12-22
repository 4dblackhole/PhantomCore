#pragma once

#include "Rendering/ImageReadback.h"
#include "Rendering/RenderContext.h"
#include "System/Borrowed.h"
#include "Window/WindowControl.h"

#include <functional>
#include <future>

namespace PhantomCore
{
// Draws frames into a picture of their own instead of the window: the same passes, so the pixels are those a window of
// that size would show. EngineServices::offscreen lends it. For pictures nobody watches being made, such as the frames
// of a video file; it goes on while the window is minimized. Calls belong to the game-loop thread.
class IOffscreenRenderer
{
public:
    virtual ~IOffscreenRenderer() = default;

    // Runs draw once with the RenderContext of a new frame of this size (as IGameClient::Render gets the window's) and
    // submits it. Call it outside Render, where no frame is open. An empty size, or one past the largest texture, is a
    // broken contract. The image completes like RenderContext::ReadImage's: at a later frame, the window's or one drawn
    // here, or at Finish. Consecutive frames of one size share a target, which stays until Finish.
    [[nodiscard]] virtual std::shared_future<RgbaImage> RenderImage(
        WindowResolution size, const ClearColor& clearColor, const std::function<void(const RenderContext&)>& draw) = 0;
    // Waits for the GPU, completes every image asked for and lets the target go: the end of a series of frames.
    virtual void Finish() = 0;

    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept { return borrows_; }

private:
    // In the interface, so every implementation lends itself; checked after the implementation's members are gone.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

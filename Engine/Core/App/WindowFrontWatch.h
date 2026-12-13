#pragma once

namespace PhantomCore
{
// Whether the game window came back in front of other programs' windows. The main loop observes, once a pass, whether
// the window is in the background (another program is active, or the window is minimized); Observe is true for the
// first pass after such a stretch ends (UpdateContext::cameToFront). The window starts in front, so the first pass is
// not a return.
class WindowFrontWatch final
{
  public:
    [[nodiscard]] constexpr bool Observe(const bool inBackground) noexcept
    {
        const bool cameToFront = wasInBackground_ && !inBackground;
        wasInBackground_ = inBackground;
        return cameToFront;
    }

  private:
    bool wasInBackground_{};
};
} // namespace PhantomCore

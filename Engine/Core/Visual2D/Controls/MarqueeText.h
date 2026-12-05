#pragma once

// Text that scrolls sideways inside its node when it is wider than the node: after a pause the whole string moves
// left at a steady pace and a second copy follows a few characters behind, then it pauses again. Text that fits
// stays still. It lives on a node with a TextVisualComponent (CreateLabel) and clips the node to the text's area.

#include "Visual2D/Visual2DComponents.h"

#include <cstddef>
#include <string>
#include <string_view>


namespace PhantomCore
{
struct MarqueeStyle
{
    // The pace: seconds for the text to move one average character.
    double secondsPerCharacter{0.28};
    // The still time before each pass.
    double pauseSeconds{1.0};
    // Average characters between the end of the text and its following copy.
    std::size_t gapCharacters{5};
};

class MarqueeTextComponent final : public Visual2DComponent
{
public:
    // A pace that is not a finite positive number takes the default one; it is at least MinimumSecondsPerCharacter.
    explicit MarqueeTextComponent(std::wstring text = {}, MarqueeStyle style = {});

    static constexpr double MinimumSecondsPerCharacter = 0.05;

    // New text starts from the beginning again.
    void SetText(std::wstring text);
    [[nodiscard]] std::wstring_view Text() const noexcept;
    // How far the text has moved left.
    [[nodiscard]] double Offset() const noexcept;

    // Uses the renderer's measured width of the shown text, which arrives a frame after the text changes.
    void Update(double elapsedSeconds) override;

private:
    void ShowText(TextVisualComponent& visual);

    std::wstring text_;
    MarqueeStyle style_;
    double elapsedSeconds_{};
    double offset_{};
    std::size_t characters_{1};
    bool textDirty_{true};
};

// A label (CreateLabel) whose text scrolls when it does not fit.
[[nodiscard]] Visual2DNode& CreateMarqueeText(Visual2DNode& parent, Rect bounds, std::wstring text,
                                              MarqueeStyle style = {}, std::string name = "MarqueeText");

} // namespace PhantomCore

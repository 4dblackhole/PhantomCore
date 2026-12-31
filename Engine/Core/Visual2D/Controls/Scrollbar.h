#pragma once

// The bar of a ScrollView: a grab strip with a rail and a thumb that shows the view's position and moves it.

#include "Visual2D/Controls/ControlStyle.h"

#include <optional>
#include <string>


namespace PhantomCore
{
struct ScrollbarStyle
{
    Color rail{0.0F, 0.0F, 0.0F, 0.08F};
    // The thumb at rest, under the pointer and while held.
    StateColors thumb{StateColors::Solid({0.0F, 0.0F, 0.0F, 0.4F})};
    // The drawn rail and thumb are this share of the strip's thickness, centred in it.
    float barRatio{0.5F};
    // The thumb is never shorter than this (or the strip).
    float minimumThumbLength{32.0F};
};

// Follows the ScrollViewComponent of its parent node: hidden while the view cannot scroll, the thumb's length is
// the share of the content in view. Pressing the thumb keeps the grab point; pressing the rail brings the thumb's
// centre under the pointer; either drag follows the pointer, also outside the strip, until release.
class ScrollbarComponent final : public Visual2DComponent
{
public:
    explicit ScrollbarComponent(ScrollbarStyle style = {}) noexcept;

    [[nodiscard]] const ScrollbarStyle& Style() const noexcept;
    void SetStyle(ScrollbarStyle style);
    [[nodiscard]] bool IsDragging() const noexcept;
    [[nodiscard]] bool IsShown() const noexcept;

    void Update(double elapsedSeconds) override;
    // The strip takes the pointer only while shown (a hidden node would no longer update and show again).
    [[nodiscard]] bool HitTest(Point localPosition) const noexcept override;
    void OnPointerEnter(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerLeave(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerMove(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerPress(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions) override;
    // A press that ends another way (the router's Reset, the bar hidden) ends the drag too.
    void OnPressEnded() noexcept override;

private:
    struct Parts
    {
        Visual2DNode& rail;  // style-allow(reference-member): found for one call
        Visual2DNode& thumb; // style-allow(reference-member): found for one call
    };
    // The view of the parent node; null when the bar is not under a scroll view.
    [[nodiscard]] const class ScrollViewComponent* View() const noexcept;
    [[nodiscard]] class ScrollViewComponent* View() noexcept;
    [[nodiscard]] Parts EnsureParts();
    // Places the rail and thumb from the view; hides the strip when it cannot scroll.
    void Layout();
    void Paint();
    [[nodiscard]] bool Vertical() const noexcept;
    [[nodiscard]] float Length() const noexcept;
    [[nodiscard]] float ThumbLength() const noexcept;
    [[nodiscard]] float ThumbStart() const noexcept;
    [[nodiscard]] float Travel() const noexcept;
    // The pointer's distance from the strip's leading end, in the strip's own units.
    [[nodiscard]] float AlongStrip(Point canvasPosition) const;
    [[nodiscard]] bool OnThumb(Point canvasPosition) const;
    void DragTo(Point canvasPosition);

    ScrollbarStyle style_;
    std::optional<NodeId> rail_;
    std::optional<NodeId> thumb_;
    // Distance from the thumb's leading end to the pointer while dragging.
    float grab_{};
    // The pointer's last canvas position over the strip or during a drag: the thumb follows it again when the view
    // changes under a drag, and the hover look follows a thumb that moved under a resting pointer.
    std::optional<Point> pointer_;
    bool dragging_{};
    bool pointed_{};
    bool shown_{};
    std::uint64_t followedRevision_{};
    Size laidOutSize_{};
    std::optional<ControlState> painted_;
};

// A scrollbar for scrollView (a node holding a ScrollViewComponent) whose strip is rail in that node's coordinates,
// inside the view or beside it (only the content is clipped). It is a child of scrollView, above the content.
[[nodiscard]] Visual2DNode& CreateScrollbar(Visual2DNode& scrollView, Rect rail, ScrollbarStyle style = {},
                                            std::string name = "Scrollbar");

} // namespace PhantomCore

#pragma once

// A clipped area whose content scrolls along one axis. The scroll view is the one owner of the scroll position:
// its range, the wheel and the clip. A Scrollbar, a list that makes only its visible rows, or keyboard movement
// read and change the position through it.

#include "Visual2D/Visual2DNode.h"

#include <cstdint>
#include <optional>
#include <string>


namespace PhantomCore
{
enum class ScrollAxis : std::uint8_t
{
    Vertical,
    Horizontal,
};

class ScrollViewComponent final : public Visual2DComponent
{
public:
    explicit ScrollViewComponent(ScrollAxis axis = ScrollAxis::Vertical) noexcept;

    [[nodiscard]] ScrollAxis Axis() const noexcept;
    // The node that moves, a child of this one with its size. Its children use its own Y-up coordinates; the view
    // shows it from its top (or left) edge, so a vertical list places a row that starts `top` below the start at
    // y = height - top - rowHeight, below zero past the first screen.
    [[nodiscard]] Visual2DNode& Content();
    [[nodiscard]] float ContentLength() const noexcept;
    void SetContentLength(float length);
    // The length the content is seen through; empty (the default) uses the node's size along the axis.
    [[nodiscard]] float ViewportLength() const noexcept;
    void SetViewportLength(std::optional<float> length);

    // 0 shows the content's start; the position never passes MaximumOffset.
    [[nodiscard]] float Offset() const noexcept;
    [[nodiscard]] float MaximumOffset() const noexcept;
    [[nodiscard]] bool IsScrollable() const noexcept;
    // Each returns whether the position moved.
    bool SetOffset(float offset);
    bool ScrollBy(float delta);
    // Scrolls as little as possible to show [begin, end) of the content: to its start when the start is before the
    // view, else to its end when the end is past it (a range longer than the view whose start shows ends at the
    // view's end).
    bool ScrollToShow(float begin, float end);
    // Content units one wheel unit scrolls; a positive turn (away from the user) scrolls back.
    [[nodiscard]] float WheelStep() const noexcept;
    void SetWheelStep(float step);
    // Changes whenever the position, the content or the viewport length changes, for what follows the view.
    [[nodiscard]] std::uint64_t Revision() const noexcept;

    // Off by default. On, a left press on the view itself (not on a control inside) and a drag move the content with
    // the pointer until the press ends.
    [[nodiscard]] bool DragScrolls() const noexcept;
    void SetDragScrolls(bool dragScrolls) noexcept;
    [[nodiscard]] bool IsDragging() const noexcept;

    void Update(double elapsedSeconds) override;
    void OnPointerWheel(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerPress(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerMove(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPressEnded() noexcept override;
    // Uses the wheel while it can scroll, also at its end; the turn over a card or a row inside reaches it.
    [[nodiscard]] bool UsesWheel() const noexcept override;

private:
    [[nodiscard]] Visual2DNode* FindContent() noexcept;
    // Clamps the position, sizes and moves the content and sets the clip.
    void Apply();

    ScrollAxis axis_{ScrollAxis::Vertical};
    // The content node, a child of the owner, found again by id.
    std::optional<NodeId> content_;
    float contentLength_{};
    std::optional<float> viewportLength_;
    float offset_{};
    float wheelStep_{40.0F};
    bool dragScrolls_{};
    // The pointer's last position in the view's own coordinates while a drag scrolls it.
    std::optional<Point> dragPoint_;
    Size appliedSize_{};
    std::uint64_t revision_{};
};

// A scroll view at bounds under parent: a node with the view and its content child.
[[nodiscard]] Visual2DNode& CreateScrollView(Visual2DNode& parent, Rect bounds, ScrollAxis axis = ScrollAxis::Vertical,
                                             std::string name = "ScrollView");

} // namespace PhantomCore

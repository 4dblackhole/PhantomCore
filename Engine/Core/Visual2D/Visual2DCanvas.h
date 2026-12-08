#pragma once

#include "Visual2D/Visual2DNode.h"
#include "Visual2D/Visual2DOverlayLayer.h"

#include <array>
#include <optional>
#include <vector>


namespace PhantomCore
{
enum class CanvasScaleMode : std::uint8_t
{
    Fixed,
    FixedHeight,
};

// Owns one Visual2D tree and nine non-rendering anchor nodes. Canvas-local
// coordinates are centered with positive Y pointing upward. A Canvas may
// cover the whole viewport or only a panel-sized logical region. FixedHeight
// keeps the logical height constant and expands only the logical width.
class Visual2DCanvas final
{
public:
    // A standalone canvas: its nodes take their ids from a NodeIdSource the canvas owns.
    explicit Visual2DCanvas(
        Size referenceSize = {1280.0F, 720.0F},
        CanvasScaleMode scaleMode = CanvasScaleMode::FixedHeight);
    // A canvas of a larger scope: its nodes take their ids from that scope's source (ScreenVisual2DManager
    // lends its own), which must outlive the canvas.
    Visual2DCanvas(
        NodeIdSource& nodeIds,
        Size referenceSize,
        CanvasScaleMode scaleMode);
    Visual2DCanvas(const Visual2DCanvas&) = delete;
    Visual2DCanvas& operator=(const Visual2DCanvas&) = delete;

    [[nodiscard]] Size ReferenceSize() const noexcept;
    [[nodiscard]] Size LogicalSize() const noexcept;
    [[nodiscard]] Size ViewportSize() const noexcept;
    [[nodiscard]] float PixelScale() const noexcept;
    [[nodiscard]] CanvasScaleMode ScaleMode() const noexcept;
    void SetViewportSize(Size viewportSize);
    void SetFixedLogicalSize(Size logicalSize);
    // Where this Canvas lies in the window when its top-left is at screenOrigin client pixels.
    [[nodiscard]] CanvasScreenPlacement ScreenPlacement(Point screenOrigin = {}) const noexcept;
    // A Canvas point in top-left client pixels: the inverse of MapScreenPointer.
    [[nodiscard]] Point MapToScreen(Point canvasPosition, Point screenOrigin = {}) const noexcept;

    // Popups, dialogs and hints above the tree (see Visual2DOverlayLayer).
    [[nodiscard]] Visual2DOverlayLayer& Overlays() noexcept;
    [[nodiscard]] const Visual2DOverlayLayer& Overlays() const noexcept;
    [[nodiscard]] Visual2DNode& Root() noexcept;
    [[nodiscard]] const Visual2DNode& Root() const noexcept;
    [[nodiscard]] Visual2DNode& AnchorNode(Anchor anchor) noexcept;
    [[nodiscard]] const Visual2DNode& AnchorNode(Anchor anchor) const noexcept;
    [[nodiscard]] Visual2DNode& CreateNode(
        Anchor anchor = Anchor::TopLeft,
        std::string name = {});
    [[nodiscard]] Visual2DNode* FindNode(NodeId id) noexcept;
    [[nodiscard]] const Visual2DNode* FindNode(NodeId id) const noexcept;
    [[nodiscard]] bool RemoveNode(NodeId id) noexcept;

    void Update(double elapsedSeconds);
    // Replaces the contents of packets with the tree's packets in paint order. A renderer passes the same
    // vector every frame, so the list reuses its capacity instead of allocating per Render.
    void CollectDrawList(std::vector<DrawPacket>& packets) const;
    // The same list in a new vector, for inspection and tests.
    [[nodiscard]] std::vector<DrawPacket> BuildDrawList() const;
    [[nodiscard]] std::vector<Action> TakeActions();
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

private:
    friend class Visual2DInputRouter;
    friend class Visual2DKeyboardRouter;

    // skip: a node whose subtree the test passes over.
    [[nodiscard]] Visual2DNode::HitResult HitTest(Point position, const Visual2DNode* skip = nullptr);
    void CreateAnchors();
    void UpdateAnchorTransforms();
    [[nodiscard]] static std::size_t AnchorIndex(Anchor anchor) noexcept;
    [[nodiscard]] static Point AnchorPivot(Anchor anchor) noexcept;

    Size referenceSize_{};
    Size logicalSize_{};
    Size viewportSize_{};
    float pixelScale_{1.0F};
    CanvasScaleMode scaleMode_{CanvasScaleMode::FixedHeight};
    // The source of a standalone canvas; unused by a canvas that borrows its scope's. Declared before root_,
    // so it outlives the tree that borrows it.
    NodeIdSource ownedNodeIds_;
    Visual2DNode root_;
    std::array<NodeId, 9> anchorIds_{};
    std::vector<Action> actions_;
    // Declared after root_ and actions_, which it borrows.
    Visual2DOverlayLayer overlays_;
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

// Converts an absolute top-left-origin screen pixel to centered, Y-up
// Canvas-local coordinates. The viewport clips only the physical screen;
// points outside the Canvas are intentionally preserved so pointer capture
// can continue while dragging.
[[nodiscard]] std::optional<Point> MapScreenPointer(
    Point screenPosition,
    Size viewportSize,
    const Visual2DCanvas& canvas,
    Point canvasOrigin = {}) noexcept;

} // namespace PhantomCore

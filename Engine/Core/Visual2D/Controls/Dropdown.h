#pragma once

// A box that shows one value of a list and opens the list (a PopupList in the Canvas's overlay layer) on a click.

#include "Visual2D/Controls/PopupList.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>


namespace PhantomCore
{
class Visual2DOverlayLayer;

struct DropdownStyle
{
    // The box's value; its frame is the node's Sprite, which the game styles.
    ControlTextStyle value{};
    // The value of a box without items or a disabled box.
    Color mutedValue{0.294F, 0.380F, 0.518F, 0.6F};
    float valueLeft{12.0F};
    // Room at the right for the chevron.
    float arrowRoom{30.0F};
    // The chevron, closed and open (it points up while the list is open).
    Color arrow{0.0F, 0.0F, 0.0F, 0.6F};
    Color openArrow{0.0F, 0.0F, 0.0F, 1.0F};
    // The list keeps this far from the Canvas's edges.
    float screenMargin{8.0F};
    // The list, at the box's own scale; its lengths grow with the box's size on screen.
    PopupListStyle list{};
};

// The value is the box's: SelectedIndex, SetItems and SetSelectedIndex never report anything. A click opens the
// list under the box (above it when there is no room below, never past the Canvas's edges), at least as wide as
// the box. Choosing an item reports SelectionChanged from the box node; Escape, Tab or a press or wheel turn
// outside report Dismissed and keep the value. The open list takes the keyboard in its search field over the box:
// typed text filters the items (see PopupListComponent). It sits above everything in its Canvas, closes any other
// open list and closes by itself when the box leaves the tree. A disabled box does not open.
class DropdownComponent final : public PopupListOwner
{
public:
    explicit DropdownComponent(DropdownStyle style = {}, std::vector<std::wstring> items = {});

    [[nodiscard]] const DropdownStyle& Style() const noexcept;
    void SetStyle(DropdownStyle style);
    [[nodiscard]] const std::vector<std::wstring>& Items() const noexcept;
    // Closes an open list; the selection becomes the first item when it no longer fits.
    void SetItems(std::vector<std::wstring> items);
    [[nodiscard]] std::size_t SelectedIndex() const noexcept;
    // False (and no change) when index is outside the items.
    bool SetSelectedIndex(std::size_t index);

    [[nodiscard]] bool IsOpen() const noexcept;
    // Opens the list in overlays (the box's Canvas's layer); false when it is open, disabled or not in a tree.
    bool Open(Visual2DOverlayLayer& overlays);
    // Closes the list without a choice and without an action.
    void Close() noexcept;
    // The open list's node; null while closed.
    [[nodiscard]] Visual2DNode* List() noexcept;

    void Update(double elapsedSeconds) override;
    void OnPointerClick(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnListChosen(std::size_t index) override;

private:
    struct Parts
    {
        Visual2DNode& value;      // style-allow(reference-member): found for one call
        Visual2DNode& arrowLeft;  // style-allow(reference-member): found for one call
        Visual2DNode& arrowRight; // style-allow(reference-member): found for one call
    };

    [[nodiscard]] Parts EnsureParts();
    [[nodiscard]] const Visual2DNode& Root() const noexcept;
    [[nodiscard]] Visual2DNode& Root() noexcept;
    void LayoutBox();
    void ShowValue();
    // Sizes and places the open list for where the box is now; always, or only when its bounds change.
    void PlaceList(Visual2DNode& list, bool always);
    // The box's size on screen over its own size: the list's lengths follow it.
    [[nodiscard]] float BoxScale() const noexcept;
    // Gives the open list the style at scale and places it again.
    void Restyle(Visual2DNode& list, float scale);

    DropdownStyle style_;
    std::vector<std::wstring> items_;
    std::size_t selected_{};
    std::optional<NodeId> value_;
    std::optional<NodeId> arrowLeft_;
    std::optional<NodeId> arrowRight_;
    // The open list's node, inside the overlay layer, found again by id; empty once it closed.
    std::optional<NodeId> list_;
    Size laidOut_{};
    // The scale the open list's style was made at, and the box's place in the Canvas when the list was placed.
    float listScale_{1.0F};
    Rect placedBox_{};
    bool shownOpen_{};
    bool shownEnabled_{true};
};

// A box (a Sprite the game styles, a collider and the drop-down) at bounds under parent.
[[nodiscard]] Visual2DNode& CreateDropdown(Visual2DNode& parent, Rect bounds, std::vector<std::wstring> items,
                                           DropdownStyle style = {}, std::string name = "Dropdown");

} // namespace PhantomCore

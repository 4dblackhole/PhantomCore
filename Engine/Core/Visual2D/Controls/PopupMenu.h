#pragma once

// A menu opened at a point (a right-click): a PopupList of items without a chosen one, in the overlay layer. The
// game owns the items and what each does; the menu only reports which was chosen.

#include "Visual2D/Controls/PopupList.h"

#include <string>
#include <vector>


namespace PhantomCore
{
struct PopupMenuItem
{
    std::wstring label;
    // A rule above the item starts a group (none above the first item).
    bool ruleBefore{};
    // A text at the item's right end (its key, "Ctrl+S"), a check before it (the current choice), and whether it can be
    // chosen: a disabled item is drawn faint and is never the pointed row. A label that would reach its detail is cut.
    std::wstring detail;
    bool checked{};
    bool enabled{true};
};

struct PopupMenuStyle
{
    PopupListStyle list{};
    // The menu is at least this wide, wider when an item needs it (up to the list's maximum width).
    float width{200.0F};
    // Room kept between the menu and the Canvas's edges.
    float screenMargin{0.0F};
};

// Opens a menu of items for owner with its corner at point (Canvas coordinates, Y up): below and to the right of the
// point, to the left and above it when there is no room there, and never past the Canvas's edges. A click on an item
// or Enter reports SelectionChanged{index} from owner and closes it; Escape, Tab or a press outside closes it with
// Dismissed from owner. A wheel turn outside scrolls what lies below and leaves the menu open. It closes by itself, reporting nothing more, when owner leaves the tree. One menu or list is
// open at a time and the keyboard stays in it. Returns its overlay id; 0 when there are no items.
OverlayId OpenPopupMenu(Visual2DOverlayLayer& overlays, Visual2DNode& owner, Point point,
                        const std::vector<PopupMenuItem>& items, const PopupMenuStyle& style);

} // namespace PhantomCore

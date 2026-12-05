#include "Visual2D/Controls/PopupMenu.h"

#include <algorithm>
#include <utility>


namespace PhantomCore
{
namespace
{
    // The Canvas size: the size of the tree's root.
    [[nodiscard]] Size CanvasSize(const Visual2DNode& node) noexcept
    {
        const Visual2DNode* root = &node;
        while (root->Parent() != nullptr)
            root = root->Parent();
        return root->NodeSize();
    }

    // Where a length starting at point goes along one axis: forward from it when it fits, else back from it, and
    // inside [low, high] either way.
    [[nodiscard]] float Place(const float point, const float length, const bool forward, const float low,
                              const float high) noexcept
    {
        const float ahead = forward ? point : point - length;
        const float behind = forward ? point - length : point;
        const bool fits = forward ? ahead + length <= high : ahead >= low;
        const float start = fits ? ahead : behind;
        return std::clamp(start, low, std::max(high - length, low));
    }
}

OverlayId OpenPopupMenu(Visual2DOverlayLayer& overlays, Visual2DNode& owner, const Point point,
                        const std::vector<PopupMenuItem>& items, const PopupMenuStyle& style)
{
    if (items.empty())
        return 0;
    std::vector<std::wstring> labels;
    std::vector<std::size_t> rules;
    std::vector<PopupRowMarks> marks;
    labels.reserve(items.size());
    marks.reserve(items.size());
    for (std::size_t index = 0; index < items.size(); ++index)
    {
        labels.push_back(items[index].label);
        marks.push_back({items[index].detail, items[index].checked, items[index].enabled});
        if (items[index].ruleBefore)
            rules.push_back(index);
    }
    auto list = CreatePopupList(owner.NodeIds(), style.list, std::move(labels), std::nullopt, owner.Id(), "PopupMenu");
    // The layer takes the node; it stays at this address.
    Visual2DNode& node = *list;
    auto& component = *node.GetComponent<PopupListComponent>();
    component.SetRulesBefore(std::move(rules));
    component.SetRowMarks(std::move(marks));
    const Size canvas = CanvasSize(owner);
    const float width = component.PreferredWidth(style.width);
    const float height = component.PreferredHeight();
    const float halfWidth = canvas.width * 0.5F - style.screenMargin;
    const float halfHeight = canvas.height * 0.5F - style.screenMargin;
    // Right of the point, then below it (Y up: the menu's top at the point).
    const float left = Place(point.x, width, true, -halfWidth, halfWidth);
    const float bottom = Place(point.y, height, false, -halfHeight, halfHeight);
    component.Place({left, bottom, width, height}, true);
    // Unlike a drop-down's list, a menu stays open while the wheel scrolls the list it was opened over.
    OverlayPolicy policy = PopupListPolicy();
    policy.wheelPassesThrough = true;
    return overlays.Open(owner.Id(), std::move(list), policy);
}

} // namespace PhantomCore

#include "Visual2D/Controls/Dropdown.h"

#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DOverlayLayer.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char ValueName[] = "Dropdown.Value";
    constexpr char ArrowLeftName[] = "Dropdown.ArrowLeft";
    constexpr char ArrowRightName[] = "Dropdown.ArrowRight";
    // The chevron: two short bars a quarter turn from flat, centred this far from the box's right edge.
    constexpr float ArrowCentreFromRight = 17.0F;
    constexpr float ArrowSpread = 2.5F, ArrowRise = 0.5F, ArrowLength = 7.5F, ArrowThickness = 2.0F;
    constexpr float QuarterTurn = std::numbers::pi_v<float> * 0.25F;
    // A box scale this close to the open list's is the same (transform rounding), so the list is not rebuilt.
    constexpr float ScaleTolerance = 0.001F;

    [[nodiscard]] Visual2DNode* FindChild(Visual2DNode& parent, const std::optional<NodeId> id) noexcept
    {
        if (!id.has_value())
            return nullptr;
        for (const auto& child : parent.Children())
        {
            if (child->Id() == *id)
                return child.get();
        }
        return nullptr;
    }

    void Fill(Visual2DNode& node, const Color color)
    {
        if (auto* sprite = node.GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(StateColors::Solid(color));
    }

    void PlaceStroke(Visual2DNode& stroke, const Point centre, const float angle)
    {
        stroke.SetSize({ArrowLength, ArrowThickness});
        stroke.SetPosition(centre);
        stroke.Transform().SetRotationRollPitchYaw(0.0F, 0.0F, angle);
    }

    [[nodiscard]] bool SameRect(const Rect& left, const Rect& right) noexcept
    {
        const bool place = left.x == right.x && left.y == right.y;
        const bool size = left.width == right.width && left.height == right.height;
        return place && size;
    }

}

DropdownComponent::DropdownComponent(DropdownStyle style, std::vector<std::wstring> items)
    : style_(std::move(style)), items_(std::move(items))
{
}

const DropdownStyle& DropdownComponent::Style() const noexcept
{
    return style_;
}

void DropdownComponent::SetStyle(DropdownStyle style)
{
    style_ = std::move(style);
    laidOut_ = {};
    ShowValue();
    if (Visual2DNode* list = List())
        Restyle(*list, BoxScale());
}

const std::vector<std::wstring>& DropdownComponent::Items() const noexcept
{
    return items_;
}

void DropdownComponent::SetItems(std::vector<std::wstring> items)
{
    Close();
    items_ = std::move(items);
    if (selected_ >= items_.size())
        selected_ = 0;
    ShowValue();
}

std::size_t DropdownComponent::SelectedIndex() const noexcept
{
    return selected_;
}

bool DropdownComponent::SetSelectedIndex(const std::size_t index)
{
    if (index >= items_.size())
        return false;
    selected_ = index;
    ShowValue();
    if (Visual2DNode* list = List())
    {
        if (auto* component = list->GetComponent<PopupListComponent>())
            component->SetChosen(index);
    }
    return true;
}

const Visual2DNode& DropdownComponent::Root() const noexcept
{
    const Visual2DNode* root = &Owner();
    while (root->Parent() != nullptr)
        root = root->Parent();
    return *root;
}

Visual2DNode& DropdownComponent::Root() noexcept
{
    Visual2DNode* root = &Owner();
    while (root->Parent() != nullptr)
        root = root->Parent();
    return *root;
}

bool DropdownComponent::IsOpen() const noexcept
{
    return list_.has_value() && Root().Find(*list_) != nullptr;
}

Visual2DNode* DropdownComponent::List() noexcept
{
    return list_.has_value() ? Root().Find(*list_) : nullptr;
}

bool DropdownComponent::Open(Visual2DOverlayLayer& overlays)
{
    if (IsOpen() || !Owner().IsEnabled())
        return false;
    listScale_ = BoxScale();
    auto list = CreatePopupList(Owner().NodeIds(), style_.list.Scaled(listScale_), items_, selected_, Owner().Id());
    // The layer takes the node; it stays at this address.
    Visual2DNode& node = *list;
    if (overlays.Open(Owner().Id(), std::move(list), PopupListPolicy()) == 0)
        return false;
    list_ = node.Id();
    PlaceList(node, true);
    LayoutBox();
    ShowValue();
    return true;
}

void DropdownComponent::Close() noexcept
{
    if (Visual2DNode* list = List())
        static_cast<void>(Visual2DOverlayLayer::CloseContaining(*list));
    list_.reset();
}

DropdownComponent::Parts DropdownComponent::EnsureParts()
{
    Visual2DNode* value = FindChild(Owner(), value_);
    if (value == nullptr)
    {
        value = &CreateLabel(Owner(), {}, L"", ValueName);
        value->GetComponent<TextVisualComponent>()->SetHorizontalAlignment(TextAlignment::Leading);
        value_ = value->Id();
        laidOut_ = {};
    }
    Visual2DNode* left = FindChild(Owner(), arrowLeft_);
    if (left == nullptr)
    {
        left = &CreatePanel(Owner(), {0.0F, 0.0F, 1.0F, 1.0F}, ArrowLeftName);
        left->SetPivot({0.5F, 0.5F});
        arrowLeft_ = left->Id();
        laidOut_ = {};
    }
    Visual2DNode* right = FindChild(Owner(), arrowRight_);
    if (right == nullptr)
    {
        right = &CreatePanel(Owner(), {0.0F, 0.0F, 1.0F, 1.0F}, ArrowRightName);
        right->SetPivot({0.5F, 0.5F});
        arrowRight_ = right->Id();
        laidOut_ = {};
    }
    return {*value, *left, *right};
}

void DropdownComponent::LayoutBox()
{
    const Parts parts = EnsureParts();
    const Size size = Owner().NodeSize();
    laidOut_ = size;
    shownOpen_ = IsOpen();
    const float width = std::max(size.width - style_.valueLeft - style_.arrowRoom, 1.0F);
    parts.value.SetBounds({style_.valueLeft, 0.0F, width, size.height});
    parts.value.SetClipRect({0.0F, 0.0F, width, size.height});
    // A "v" when closed, flipped while the list is open.
    const Point centre{size.width - ArrowCentreFromRight, size.height * 0.5F};
    const float rise = shownOpen_ ? -1.0F : 1.0F;
    PlaceStroke(parts.arrowLeft, {centre.x - ArrowSpread, centre.y + ArrowRise * rise}, -QuarterTurn * rise);
    PlaceStroke(parts.arrowRight, {centre.x + ArrowSpread, centre.y + ArrowRise * rise}, QuarterTurn * rise);
}

void DropdownComponent::ShowValue()
{
    const Parts parts = EnsureParts();
    const bool empty = items_.empty();
    const std::wstring& value = empty ? style_.list.emptyText : items_[selected_];
    auto& text = *parts.value.GetComponent<TextVisualComponent>();
    if (text.Text() != value)
        text.SetText(value);
    text.SetFont(style_.value.fonts.For(value));
    text.SetFontSize(style_.value.size);
    text.SetFontWeight(style_.value.weight);
    shownEnabled_ = Owner().IsEnabled();
    text.SetTextColor(empty || !shownEnabled_ ? style_.mutedValue : style_.value.color);
    const Color arrow = IsOpen() ? style_.openArrow : style_.arrow;
    Fill(parts.arrowLeft, arrow);
    Fill(parts.arrowRight, arrow);
}

float DropdownComponent::BoxScale() const noexcept
{
    const float height = Owner().NodeSize().height;
    return height > 0.0F ? Owner().BoundsInCanvas().height / height : 1.0F;
}

void DropdownComponent::Restyle(Visual2DNode& list, const float scale)
{
    if (auto* component = list.GetComponent<PopupListComponent>())
        component->SetStyle(style_.list.Scaled(scale));
    listScale_ = scale;
    PlaceList(list, true);
}

// Under the box when it fits there, else above it; when neither side has room, on the roomier side, shorter (the
// rest scrolls). Never past the Canvas's edges.
void DropdownComponent::PlaceList(Visual2DNode& list, const bool always)
{
    auto* component = list.GetComponent<PopupListComponent>();
    if (component == nullptr)
        return;
    const Rect box = Owner().BoundsInCanvas();
    const Size screen = Root().NodeSize();
    const float width = component->PreferredWidth(box.width);
    const float wanted = component->PreferredHeight();
    const float below = box.y - (-screen.height * 0.5F + style_.screenMargin);
    const float over = screen.height * 0.5F - style_.screenMargin - (box.y + box.height);
    const bool fitsBelow = wanted <= below;
    const bool above = !fitsBelow && (wanted <= over || over > below);
    const float height = std::max(std::min(wanted, above ? over : below), 0.0F);
    const float bottom = above ? box.y + box.height : box.y - height;
    const float leftmost = -screen.width * 0.5F + style_.screenMargin;
    const float left = std::clamp(box.x, leftmost, std::max(screen.width * 0.5F - width - style_.screenMargin, leftmost));
    const Rect bounds{left, bottom, width, height};
    // The box may move while the list keeps its bounds (it is pinned to the Canvas's edge): the search follows the box.
    const bool moved = !SameRect(list.Bounds(), bounds) || !SameRect(placedBox_, box);
    if (always || moved)
    {
        placedBox_ = box;
        component->Place(bounds, !above);
        // The search covers the box up to its chevron, which stays in view.
        const float arrowRoom = style_.arrowRoom * listScale_;
        component->PlaceSearch({box.x, box.y, std::max(box.width - arrowRoom, 0.0F), box.height});
    }
}

void DropdownComponent::Update(double)
{
    Visual2DNode* list = List();
    if (list == nullptr)
        list_.reset();
    const Size size = Owner().NodeSize();
    const bool open = list != nullptr;
    const bool resized = size.width != laidOut_.width || size.height != laidOut_.height;
    if (resized || open != shownOpen_)
    {
        LayoutBox();
        ShowValue();
    }
    else if (Owner().IsEnabled() != shownEnabled_)
        ShowValue();
    if (list == nullptr)
        return;
    // The box grew or shrank on screen (a panel scaled): the list follows its size.
    if (const float scale = BoxScale(); std::abs(scale - listScale_) > ScaleTolerance)
        Restyle(*list, scale);
    else
        PlaceList(*list, false);
}

void DropdownComponent::OnPointerClick(const PointerEvent& event, std::vector<Action>&)
{
    // While the list is open its scrim covers the box, so a click here comes only while it is closed.
    if (event.overlays != nullptr && event.Button() == PointerButton::Left)
        static_cast<void>(Open(*event.overlays));
}

void DropdownComponent::OnListChosen(const std::size_t index)
{
    if (index < items_.size())
        selected_ = index;
    ShowValue();
}

Visual2DNode& CreateDropdown(Visual2DNode& parent, const Rect bounds, std::vector<std::wstring> items,
                             DropdownStyle style, std::string name)
{
    Visual2DNode& node = CreatePanel(parent, bounds, std::move(name));
    node.AddComponent<RectangleCollider2DComponent>();
    node.AddComponent<DropdownComponent>(std::move(style), std::move(items)).Update(0.0);
    return node;
}

} // namespace PhantomCore

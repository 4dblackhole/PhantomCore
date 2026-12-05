#pragma once

// A list of text rows that the pointer and the keys move through and choose from: the open part of a drop-down.
// It scrolls with a ScrollView and its Scrollbar and keeps nodes only for the rows in view, so a long list opens
// as fast as a short one.

#include "Visual2D/Controls/ControlStyle.h"
#include "Visual2D/Controls/Scrollbar.h"
#include "Visual2D/Visual2DOverlayLayer.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>


namespace PhantomCore
{
struct PopupListStyle
{
    float rowHeight{34.0F};
    // Rows in view before the list scrolls.
    float visibleRows{8.5F};
    // Room above and below the rows.
    float padding{4.0F};
    float maximumWidth{360.0F};
    // Room before an item's text (the check stands there) and after it.
    float textLeft{34.0F};
    float textRight{14.0F};
    Color panel{1.0F, 1.0F, 1.0F, 1.0F};
    // The panel's corners; 0 for square ones.
    float cornerRadius{0.0F};
    // The line along the list's edge next to its opener.
    Color edge{0.0F, 0.0F, 0.0F, 1.0F};
    float edgeThickness{3.0F};
    ControlTextStyle item{};
    ControlTextStyle chosenItem{};
    // The row the pointer or the keys point at: a fill and a bar along its left edge.
    Color activeFill{0.0F, 0.0F, 0.0F, 0.09F};
    Color activeBar{0.0F, 0.0F, 0.0F, 1.0F};
    float activeBarWidth{3.0F};
    // The check before the chosen item.
    Color check{0.0F, 0.0F, 0.0F, 1.0F};
    // The line across the top of a row that starts a group (SetRulesBefore), inset from both sides.
    Color rule{0.0F, 0.0F, 0.0F, 0.2F};
    float ruleThickness{1.0F};
    float ruleInset{12.0F};
    // Room added above a row that starts a group; the rule is drawn in its middle (0: the rule tops the row).
    float ruleGap{0.0F};
    // The one row of a list without items.
    std::wstring emptyText{L"No items"};
    ControlTextStyle empty{};
    ScrollbarStyle scrollbar{};
    float scrollbarThickness{12.0F};

    // Every length times scale, for a list that follows its opener's size on screen.
    [[nodiscard]] PopupListStyle Scaled(float scale) const;
};

// The component that opened a list hears its choice here. It sits on the opener node, which the list finds again by
// id when the user chooses.
class PopupListOwner : public Visual2DComponent
{
public:
    virtual void OnListChosen(std::size_t index) = 0;
};

// Lives on the list's node, which an overlay holds. A click on a row or Enter chooses the pointed row: the list
// reports SelectionChanged from the opener, tells the opener's PopupListOwner and closes its overlay. Escape and
// Tab close it with Dismissed. Keys: Up, Down, Home, End, Page Up and Page Down move the pointed row; typed letters
// find the next item that starts with them (letters typed within a second make one prefix).
class PopupListComponent final : public Visual2DComponent
{
public:
    // opener: the node that opened the list; its actions come from there. chosen: the item checked and pointed at
    // first; none for a menu, whose rows are pointed at only by the pointer or the keys.
    PopupListComponent(PopupListStyle style, std::vector<std::wstring> items, std::optional<std::size_t> chosen,
                       NodeId opener);

    [[nodiscard]] const std::vector<std::wstring>& Items() const noexcept;
    [[nodiscard]] std::optional<std::size_t> Chosen() const noexcept;
    // The row the pointer or the keys point at; none until one does in a list without a chosen item.
    [[nodiscard]] std::optional<std::size_t> Active() const noexcept;
    // Rows that start a group: each gets a rule across its top (none above the first row).
    void SetRulesBefore(std::vector<std::size_t> rows);
    // The width the items want (estimated from their text and the bar), at least minimum, at most the style's
    // maximum unless minimum is wider.
    [[nodiscard]] float PreferredWidth(float minimum) const noexcept;
    [[nodiscard]] float PreferredHeight() const noexcept;
    // Sizes the list at bounds (Canvas coordinates) with the edge line on top or at the bottom.
    void Place(Rect bounds, bool edgeOnTop);
    // Points at index; the keys also scroll it into view.
    void SetActive(std::size_t index, bool scrollIntoView);
    // A new chosen row (the opener's value changed while the list is open); it is pointed at and shown.
    void SetChosen(std::size_t index);
    // A new look (a new style or scale): the parts are built again at the next Place.
    void SetStyle(PopupListStyle style);
    void Choose(std::size_t index, std::vector<Action>& actions, std::int64_t timestamp);
    void Dismiss(std::vector<Action>& actions, std::int64_t timestamp);

    void Update(double elapsedSeconds) override;
    // The list keeps a wheel turn over it even when it cannot scroll.
    [[nodiscard]] bool UsesWheel() const noexcept override;
    [[nodiscard]] bool AcceptsKeyboardFocus() const noexcept override;
    void OnTextInput(const TextInputEvent& event, KeyboardContext& context, std::vector<Action>& actions) override;

private:
    struct Parts
    {
        Visual2DNode& edge;
        Visual2DNode& view;
    };

    [[nodiscard]] Parts EnsureParts();
    [[nodiscard]] class ScrollViewComponent* View() noexcept;
    [[nodiscard]] std::size_t RowCount() const noexcept;
    [[nodiscard]] float ListWidth() const noexcept;
    [[nodiscard]] bool Scrolls() const noexcept;
    // Group rules (SetRulesBefore) up to and including row index, and where a row's top is in the content.
    [[nodiscard]] std::size_t RulesThrough(std::size_t index) const noexcept;
    [[nodiscard]] float RowTop(std::size_t index) const noexcept;
    [[nodiscard]] float ContentLength() const noexcept;
    // The first row the view shows at offset.
    [[nodiscard]] std::size_t FirstRowAt(float offset) const noexcept;
    // Gives the pooled row nodes the rows the view shows now.
    void ShowRows();
    void HandleKey(std::uint16_t virtualKey, std::vector<Action>& actions);
    void FindTyped(std::wstring_view text);
    bool FindFrom(std::size_t start, std::wstring_view prefix);

    PopupListStyle style_;
    std::vector<std::wstring> items_;
    std::optional<std::size_t> chosen_;
    std::optional<std::size_t> active_;
    std::vector<std::size_t> rulesBefore_;
    NodeId opener_{};
    std::optional<NodeId> edge_;
    std::optional<NodeId> view_;
    // The pooled row nodes under the view's content, found again by id.
    std::vector<NodeId> rows_;
    Size placedSize_{};
    std::uint64_t shownRevision_{};
    bool rowsDirty_{true};
    // The pointer, not the keys, chose the pointed row last; it follows the pointer when the rows scroll under it.
    bool pointerActive_{};
    // Type-ahead: the letters typed so far and when the last one came.
    std::wstring typed_;
    double clock_{};
    double typedAt_{};
};

// How an open list sits in the overlay layer: above the rest of its Canvas, a press or wheel turn outside closes it,
// one list or menu at a time, and the keyboard stays in it.
[[nodiscard]] OverlayPolicy PopupListPolicy() noexcept;

// A list node for an overlay, sized from its items: Place it before showing it.
[[nodiscard]] std::unique_ptr<Visual2DNode> CreatePopupList(NodeIdSource& ids, PopupListStyle style,
                                                            std::vector<std::wstring> items,
                                                            std::optional<std::size_t> chosen,
                                                            NodeId opener, std::string name = "PopupList");

} // namespace PhantomCore

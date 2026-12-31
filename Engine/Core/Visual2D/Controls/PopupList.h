#pragma once

// A list of text rows that the pointer and the keys move through and choose from: the open part of a drop-down.
// It scrolls with a ScrollView and its Scrollbar and keeps nodes only for the rows in view, so a long list opens
// as fast as a short one.

#include "Visual2D/Controls/ControlStyle.h"
#include "Visual2D/Controls/Scrollbar.h"
#include "Visual2D/Visual2DOverlayLayer.h"
#include "Visual2D/Visual2DTextField.h"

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
    // A row's text at its right end (a menu item's key) and the room kept before it; the text of a row that cannot be
    // chosen.
    ControlTextStyle detail{{}, 18.0F, 400, {0.0F, 0.0F, 0.0F, 0.55F}};
    float detailGap{24.0F};
    Color disabledItem{0.0F, 0.0F, 0.0F, 0.35F};
    // The one row of a list without items, and of a search that no item matches.
    std::wstring emptyText{L"No items"};
    std::wstring noMatchText{L"No matches"};
    ControlTextStyle empty{};
    // The search field over the opener's box (PlaceSearch); it shows only while it holds text.
    TextFieldStyle search{};
    ScrollbarStyle scrollbar{};
    float scrollbarThickness{12.0F};

    // Every length times scale, for a list that follows its opener's size on screen.
    [[nodiscard]] PopupListStyle Scaled(float scale) const;
};

// What a row shows beside its text: a text at its right end, a check, and whether it can be chosen at all.
struct PopupRowMarks
{
    std::wstring detail;
    bool checked{};
    bool enabled{true};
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
// Tab close it with Dismissed. Keys: Up, Down, Home, End, Page Up and Page Down move the pointed row.
// A list with a search (PlaceSearch, a drop-down's) takes typed text, IME composition included, in a field over the
// opener: it keeps only the items that contain every word of it (SearchWords and SearchFold: case and Hangul
// composition ignored) and points at the first. Escape first empties the search, then closes; Home and End edit the
// search while it holds text.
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
    // Marks of the items in order (missing ones have none). A disabled row is drawn with disabledItem; it is never the
    // pointed row (the keys pass over it, the pointer resting on it points at nothing) and it cannot be chosen.
    // A row's text that would run into its detail is cut with an ellipsis.
    void SetRowMarks(std::vector<PopupRowMarks> marks);
    // The width the items want (estimated from their text and the bar), at least minimum, at most the style's
    // maximum unless minimum is wider.
    [[nodiscard]] float PreferredWidth(float minimum) const noexcept;
    [[nodiscard]] float PreferredHeight() const noexcept;
    // Sizes the list at bounds (Canvas coordinates) with the edge line on top or at the bottom.
    void Place(Rect bounds, bool edgeOnTop);
    // Gives the list a search over area (Canvas coordinates: the opener's box, short of its chevron). The list then
    // takes typed text with the IME on; its field is made at the first text.
    void PlaceSearch(Rect area);
    // The search field once made; none before the first typed text.
    [[nodiscard]] std::optional<NodeId> SearchField() const noexcept;
    [[nodiscard]] const std::wstring& Search() const noexcept;
    // Filters the items by text (the search field calls it as its shown text changes).
    void SetSearch(std::wstring_view text);
    // The items the search keeps, in order (every item without a search).
    [[nodiscard]] const std::vector<std::size_t>& ShownItems() const noexcept;
    // Points at index; the keys also scroll it into view. A disabled item is not pointed at.
    void SetActive(std::size_t index, bool scrollIntoView);
    // The pointer rests on the row of index: it points at it, or at nothing when the item is disabled.
    void PointAt(std::size_t index);
    // A new chosen row (the opener's value changed while the list is open); it is pointed at and shown.
    void SetChosen(std::size_t index);
    // A new look (a new style or scale): the parts are built again at the next Place.
    void SetStyle(PopupListStyle style);
    void Choose(std::size_t index, std::vector<Action>& actions, std::int64_t timestamp);
    void Dismiss(std::vector<Action>& actions, std::int64_t timestamp);
    // A key that moves the pointed row among the shown items, chooses it (Enter) or closes the list (Escape, Tab).
    void HandleKey(std::uint16_t virtualKey, std::vector<Action>& actions);

    void Update(double elapsedSeconds) override;
    // The list keeps a wheel turn over it even when it cannot scroll.
    [[nodiscard]] bool UsesWheel() const noexcept override;
    [[nodiscard]] bool AcceptsKeyboardFocus() const noexcept override;
    // A list with a search composes text: the router turns the IME on for it.
    [[nodiscard]] bool ComposesText() const noexcept override;
    void OnKeyboardFocusGained(KeyboardContext& context, std::vector<Action>& actions) override;
    void OnKeyboardFocusLost(bool commitComposition, KeyboardContext& context, std::vector<Action>& actions) override;
    void OnKeyboardTurn(KeyboardContext& context, std::vector<Action>& actions) override;
    void OnTextInput(const TextInputEvent& event, KeyboardContext& context, std::vector<Action>& actions) override;

private:
    struct Parts
    {
        Visual2DNode& edge; // style-allow(reference-member): found for one call
        Visual2DNode& view; // style-allow(reference-member): found for one call
    };

    [[nodiscard]] Parts EnsureParts();
    [[nodiscard]] class ScrollViewComponent* View() noexcept;
    // Rows shown: one per shown item, or the one empty row.
    [[nodiscard]] std::size_t RowCount() const noexcept;
    [[nodiscard]] float ListWidth() const noexcept;
    [[nodiscard]] bool Scrolls() const noexcept;
    // Whether the whole list, unfiltered, scrolls: the list keeps its size and scrollbar room while a search filters.
    [[nodiscard]] bool WholeScrolls() const noexcept;
    [[nodiscard]] float WholeContentLength() const noexcept;
    // Where item stands among the shown rows; none when the search hides it.
    [[nodiscard]] std::optional<std::size_t> PositionOf(std::size_t item) const noexcept;
    // Group rules (SetRulesBefore) of shown rows up to and including row position, and where a row's top is.
    [[nodiscard]] std::size_t RulesThrough(std::size_t position) const noexcept;
    [[nodiscard]] float RowTop(std::size_t position) const noexcept;
    [[nodiscard]] float ContentLength() const noexcept;
    // The first row the view shows at offset.
    [[nodiscard]] std::size_t FirstRowAt(float offset) const noexcept;
    // Gives the pooled row nodes the rows the view shows now.
    void ShowRows();
    // Keeps the items that match search_ in shown_.
    void Filter();
    [[nodiscard]] TextFieldComponent* EnsureSearchField(KeyboardContext& context);
    [[nodiscard]] const PopupRowMarks* MarksOf(std::size_t item) const noexcept;
    [[nodiscard]] bool Enabled(std::size_t item) const noexcept;
    // The nearest shown row from position whose item is enabled: toward step first (+1 down, -1 up), then back.
    [[nodiscard]] std::optional<std::size_t> EnabledNear(std::size_t position, int step) const noexcept;
    [[nodiscard]] float WidestText() const noexcept;
    // Scrolls the view to show item (or the top).
    void ShowFrom(std::optional<std::size_t> item);
    [[nodiscard]] TextFieldComponent* SearchComponent() noexcept;

    PopupListStyle style_;
    std::vector<std::wstring> items_;
    std::optional<std::size_t> chosen_;
    std::optional<std::size_t> active_;
    std::vector<std::size_t> rulesBefore_;
    std::vector<PopupRowMarks> marks_;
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
    // The items in order that the search keeps, and the items case-folded for it (made at the first search).
    std::vector<std::size_t> shown_;
    std::vector<std::wstring> folded_;
    // The search as typed, and its folded words (none: no search, every item shown).
    std::wstring search_;
    std::vector<std::wstring> words_;
    // The widest item's estimated text width at the style's size.
    float widestText_{};
    // Where the search field goes (the list's own coordinates) once PlaceSearch gave the list a search.
    std::optional<Rect> searchArea_;
    std::optional<NodeId> searchField_;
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

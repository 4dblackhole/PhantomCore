#include "Visual2D/Controls/PopupList.h"

#include "Text/SearchText.h"
#include "Text/TextWrap.h"
#include "Visual2D/Controls/ScrollView.h"
#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DOverlayLayer.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <numbers>
#include <utility>
#include <variant>


namespace PhantomCore
{
namespace
{
    constexpr char EdgeName[] = "PopupList.Edge";
    constexpr char ViewName[] = "PopupList.View";
    constexpr char BarName[] = "PopupList.Scrollbar";
    constexpr char RowName[] = "PopupList.Row";
    constexpr char RowBarName[] = "Bar";
    constexpr char CheckShortName[] = "Check.Short";
    constexpr char CheckLongName[] = "Check.Long";
    constexpr char LabelName[] = "Label";
    constexpr char DetailName[] = "Detail";
    constexpr char RuleName[] = "Rule";
    constexpr char SearchName[] = "PopupList.Search";
    // The search field stands above the list's other parts.
    constexpr std::int32_t SearchAbove = 3;
    // Width estimates of list items before they are measured.
    constexpr GlyphShares ItemShares{1.0F, 0.3F, 0.58F};
    // The check's strokes and place, for the 34-unit row the style's defaults use; they grow with the row.
    constexpr float BaseRowHeight = 34.0F;
    constexpr float CheckCornerX = 16.0F, CheckCornerDrop = 3.0F;
    constexpr float CheckShortLength = 6.0F, CheckLongLength = 11.0F, CheckThickness = 2.0F;
    // The strokes' centres from the corner: the short one up and left of it, the long one up and right.
    constexpr float CheckShortOffset = 2.0F, CheckLongOffset = 3.5F;
    // A list opens with its chosen row this many rows below its top.
    constexpr float RowsAboveChosen = 3.0F;
    constexpr float QuarterTurn = std::numbers::pi_v<float> * 0.25F;
    // Rows the list keeps beyond those that fit in view (one partly shown at each end).
    constexpr std::size_t SpareRows = 1;
    // Win32 Virtual-Key values; this part does not include Windows.h.
    constexpr std::uint16_t KeyTab = 0x09;
    constexpr std::uint16_t KeyReturn = 0x0D;
    constexpr std::uint16_t KeyEscape = 0x1B;
    constexpr std::uint16_t KeyPageUp = 0x21;
    constexpr std::uint16_t KeyPageDown = 0x22;
    constexpr std::uint16_t KeyEnd = 0x23;
    constexpr std::uint16_t KeyHome = 0x24;
    constexpr std::uint16_t KeyUp = 0x26;
    constexpr std::uint16_t KeyDown = 0x28;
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

    [[nodiscard]] Visual2DNode* FindNamed(Visual2DNode& parent, const std::string_view name) noexcept
    {
        for (const auto& child : parent.Children())
        {
            if (child->Name() == name)
                return child.get();
        }
        return nullptr;
    }

    void Fill(Visual2DNode& node, const Color color)
    {
        if (auto* sprite = node.GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(StateColors::Solid(color));
    }

    // One stroke of the check: a bar turned about its centre.
    void PlaceStroke(Visual2DNode& stroke, const Point centre, const float length, const float thickness,
                     const float angle)
    {
        stroke.SetSize({length, thickness});
        stroke.SetPosition(centre);
        stroke.Transform().SetRotationRollPitchYaw(0.0F, 0.0F, angle);
    }

    void StyleText(TextVisualComponent& text, const std::wstring& value, const ControlTextStyle& style)
    {
        if (text.Text() != value)
            text.SetText(value);
        text.SetFont(style.fonts.For(value));
        text.SetFontSize(style.size);
        text.SetFontWeight(style.weight);
        text.SetTextColor(style.color);
    }

    [[nodiscard]] PopupListComponent* ListOf(Visual2DNode& node) noexcept
    {
        for (Visual2DNode* at = &node; at != nullptr; at = at->Parent())
        {
            if (auto* list = at->GetComponent<PopupListComponent>())
                return list;
        }
        return nullptr;
    }

    // A pooled row: shows the item at index_ and reports the pointer to its list.
    class PopupRowComponent final : public Visual2DComponent
    {
    public:
        void SetIndex(const std::size_t index) noexcept
        {
            index_ = index;
        }
        void OnPointerEnter(const PointerEvent&, std::vector<Action>&) override
        {
            if (auto* list = ListOf(Owner()))
                list->PointAt(index_);
        }
        void OnPointerClick(const PointerEvent& event, std::vector<Action>& actions) override
        {
            if (event.Button() != PointerButton::Left)
                return;
            if (auto* list = ListOf(Owner()))
                list->Choose(index_, actions, event.timestampTicks);
        }

    private:
        std::size_t index_{};
    };

    // Keys a searching list takes itself rather than its search field: the moves, Enter, Escape and Tab; Home and End
    // only while the search is empty (they edit it otherwise).
    [[nodiscard]] bool ListKey(const std::uint16_t key, const bool searchEmpty) noexcept
    {
        const bool moves = key == KeyUp || key == KeyDown;
        const bool pages = key == KeyPageUp || key == KeyPageDown;
        const bool closing = key == KeyReturn || key == KeyEscape || key == KeyTab;
        const bool ends = (key == KeyHome || key == KeyEnd) && searchEmpty;
        const bool steps = moves || pages;
        return steps || closing || ends;
    }

    [[nodiscard]] Visual2DNode& CreateRow(Visual2DNode& content)
    {
        Visual2DNode& row = CreatePanel(content, {}, RowName);
        row.AddComponent<RectangleCollider2DComponent>();
        row.AddComponent<PopupRowComponent>();
        static_cast<void>(CreatePanel(row, {}, RowBarName));
        for (const char* name : {CheckShortName, CheckLongName})
            CreatePanel(row, {0.0F, 0.0F, 1.0F, 1.0F}, name).SetPivot({0.5F, 0.5F});
        auto& label = CreateLabel(row, {}, L"", LabelName);
        label.GetComponent<TextVisualComponent>()->SetHorizontalAlignment(TextAlignment::Leading);
        return row;
    }
}

PopupListStyle PopupListStyle::Scaled(const float scale) const
{
    PopupListStyle scaled = *this;
    for (float* length : {&scaled.rowHeight, &scaled.padding, &scaled.maximumWidth, &scaled.textLeft,
                          &scaled.textRight, &scaled.edgeThickness, &scaled.activeBarWidth, &scaled.item.size,
                          &scaled.chosenItem.size, &scaled.empty.size, &scaled.scrollbarThickness,
                          &scaled.scrollbar.minimumThumbLength, &scaled.ruleThickness, &scaled.ruleInset,
                          &scaled.cornerRadius, &scaled.ruleGap, &scaled.search.text.size, &scaled.search.caretWidth,
                          &scaled.search.compositionUnderlineThickness, &scaled.search.targetUnderlineThickness,
                          &scaled.search.cornerRadius, &scaled.search.horizontalPadding, &scaled.detail.size,
                          &scaled.detailGap})
        *length *= scale;
    return scaled;
}

PopupListComponent::PopupListComponent(PopupListStyle style, std::vector<std::wstring> items,
                                       const std::optional<std::size_t> chosen, const NodeId opener)
    : style_(std::move(style)), items_(std::move(items)), opener_(opener)
{
    if (chosen.has_value() && *chosen < items_.size())
        chosen_ = chosen;
    active_ = chosen_;
    widestText_ = WidestText();
    Filter();
}

const std::vector<std::wstring>& PopupListComponent::Items() const noexcept
{
    return items_;
}

std::optional<std::size_t> PopupListComponent::Chosen() const noexcept
{
    return chosen_;
}

std::optional<std::size_t> PopupListComponent::Active() const noexcept
{
    return active_;
}

void PopupListComponent::SetRulesBefore(std::vector<std::size_t> rows)
{
    rulesBefore_ = std::move(rows);
    rowsDirty_ = true;
}

void PopupListComponent::SetRowMarks(std::vector<PopupRowMarks> marks)
{
    marks_ = std::move(marks);
    // A disabled row is never the pointed one.
    if (active_.has_value() && !Enabled(*active_))
        active_.reset();
    widestText_ = WidestText();
    rowsDirty_ = true;
}

const PopupRowMarks* PopupListComponent::MarksOf(const std::size_t item) const noexcept
{
    return item < marks_.size() ? &marks_[item] : nullptr;
}

bool PopupListComponent::Enabled(const std::size_t item) const noexcept
{
    const PopupRowMarks* marks = MarksOf(item);
    return marks == nullptr || marks->enabled;
}

std::optional<std::size_t> PopupListComponent::EnabledNear(const std::size_t position, const int step) const noexcept
{
    const auto count = static_cast<std::ptrdiff_t>(shown_.size());
    for (const int direction : {step, -step})
    {
        for (auto at = static_cast<std::ptrdiff_t>(position); at >= 0 && at < count; at += direction)
        {
            if (Enabled(shown_[static_cast<std::size_t>(at)]))
                return static_cast<std::size_t>(at);
        }
    }
    return std::nullopt;
}

std::size_t PopupListComponent::RowCount() const noexcept
{
    return std::max<std::size_t>(shown_.size(), 1);
}

// Before it is placed, by the style's rows in view; once placed, by the room it was given.
bool PopupListComponent::Scrolls() const noexcept
{
    const float rows = static_cast<float>(RowCount());
    if (placedSize_.height <= 0.0F)
        return rows > style_.visibleRows;
    return ContentLength() > placedSize_.height - style_.padding * 2.0F;
}

bool PopupListComponent::WholeScrolls() const noexcept
{
    const float rows = static_cast<float>(std::max<std::size_t>(items_.size(), 1));
    if (placedSize_.height <= 0.0F)
        return rows > style_.visibleRows;
    return WholeContentLength() > placedSize_.height - style_.padding * 2.0F;
}

float PopupListComponent::WholeContentLength() const noexcept
{
    const std::size_t rows = std::max<std::size_t>(items_.size(), 1);
    const auto rules = std::ranges::count_if(rulesBefore_, [rows](const std::size_t row) { return row > 0 && row < rows; });
    const float gaps = style_.ruleGap > 0.0F ? static_cast<float>(rules) * style_.ruleGap : 0.0F;
    return static_cast<float>(rows) * style_.rowHeight + gaps;
}

std::optional<std::size_t> PopupListComponent::PositionOf(const std::size_t item) const noexcept
{
    const auto found = std::ranges::lower_bound(shown_, item);
    if (found == shown_.end() || *found != item)
        return std::nullopt;
    return static_cast<std::size_t>(found - shown_.begin());
}

std::size_t PopupListComponent::RulesThrough(const std::size_t position) const noexcept
{
    return static_cast<std::size_t>(std::ranges::count_if(rulesBefore_, [this, position](const std::size_t row) {
        const std::optional<std::size_t> at = PositionOf(row);
        return at.has_value() && *at > 0 && *at <= position;
    }));
}

float PopupListComponent::RowTop(const std::size_t position) const noexcept
{
    const float rules = style_.ruleGap > 0.0F ? static_cast<float>(RulesThrough(position)) : 0.0F;
    return static_cast<float>(position) * style_.rowHeight + rules * style_.ruleGap;
}

float PopupListComponent::ContentLength() const noexcept
{
    return RowTop(RowCount() - 1) + style_.rowHeight;
}

std::size_t PopupListComponent::FirstRowAt(const float offset) const noexcept
{
    // Without gaps every row is as high as the next; with them (a short menu) the rows are walked.
    if (style_.ruleGap <= 0.0F || rulesBefore_.empty())
        return static_cast<std::size_t>(std::max(std::floor(offset / style_.rowHeight), 0.0F));
    std::size_t first = 0;
    while (first + 1 < RowCount() && RowTop(first) + style_.rowHeight <= offset)
        ++first;
    return first;
}

float PopupListComponent::ListWidth() const noexcept
{
    return Owner().NodeSize().width;
}

// Both from the whole list, so a search that hides items neither narrows nor shortens the open list.
float PopupListComponent::PreferredWidth(const float minimum) const noexcept
{
    const float bar = WholeScrolls() ? style_.scrollbarThickness : 0.0F;
    const float widest = std::max(minimum, widestText_ + style_.textLeft + style_.textRight + bar);
    return std::min(widest, std::max(style_.maximumWidth, minimum));
}

// Measured once per list and style: an open list asks for its width every frame.
float PopupListComponent::WidestText() const noexcept
{
    float widest = 0.0F;
    for (std::size_t index = 0; index < items_.size(); ++index)
    {
        float width = EstimateTextWidth(items_[index], style_.item.size, ItemShares);
        if (const PopupRowMarks* marks = MarksOf(index); marks != nullptr && !marks->detail.empty())
            width += style_.detailGap + EstimateTextWidth(marks->detail, style_.detail.size, ItemShares);
        widest = std::max(widest, width);
    }
    return widest;
}

float PopupListComponent::PreferredHeight() const noexcept
{
    // Every row with its gaps while they fit in the rows in view, else the rows in view.
    const bool fits = static_cast<float>(std::max<std::size_t>(items_.size(), 1)) <= style_.visibleRows;
    const float content = fits ? WholeContentLength() : style_.visibleRows * style_.rowHeight;
    return content + style_.padding * 2.0F;
}

PopupListComponent::Parts PopupListComponent::EnsureParts()
{
    Visual2DNode* edge = FindChild(Owner(), edge_);
    if (edge == nullptr)
    {
        edge = &CreatePanel(Owner(), {}, EdgeName);
        edge->SetZIndex(2);
        Fill(*edge, style_.edge);
        edge_ = edge->Id();
    }
    Visual2DNode* view = FindChild(Owner(), view_);
    if (view == nullptr)
    {
        view = &CreateScrollView(Owner(), {}, ScrollAxis::Vertical, ViewName);
        view->SetZIndex(1);
        view->GetComponent<ScrollViewComponent>()->SetWheelStep(style_.rowHeight);
        static_cast<void>(CreateScrollbar(*view, {}, style_.scrollbar, BarName));
        view_ = view->Id();
        rows_.clear();
        rowsDirty_ = true;
    }
    return {*edge, *view};
}

ScrollViewComponent* PopupListComponent::View() noexcept
{
    Visual2DNode* view = FindChild(Owner(), view_);
    return view != nullptr ? view->GetComponent<ScrollViewComponent>() : nullptr;
}

void PopupListComponent::Place(const Rect bounds, const bool edgeOnTop)
{
    const bool first = placedSize_.width <= 0.0F;
    Owner().SetBounds(bounds);
    placedSize_ = {bounds.width, bounds.height};
    const Parts parts = EnsureParts();
    parts.edge.SetBounds({0.0F, edgeOnTop ? bounds.height - style_.edgeThickness : 0.0F, bounds.width,
                          style_.edgeThickness});
    const float viewport = std::max(bounds.height - style_.padding * 2.0F, 0.0F);
    parts.view.SetBounds({0.0F, style_.padding, bounds.width, viewport});
    auto* view = parts.view.GetComponent<ScrollViewComponent>();
    view->SetContentLength(ContentLength());
    if (Visual2DNode* bar = FindNamed(parts.view, BarName))
        bar->SetBounds({bounds.width - style_.scrollbarThickness, 0.0F, style_.scrollbarThickness, viewport});
    // A list opens at its chosen row; rebuilt while a search filters it, at the pointed row.
    if (first)
        ShowFrom(words_.empty() ? chosen_ : active_);
    rowsDirty_ = true;
    ShowRows();
}

void PopupListComponent::ShowRows()
{
    auto* view = View();
    if (view == nullptr)
        return;
    const float rowHeight = style_.rowHeight;
    // A list scaled to nothing (its box under a scale of 0) shows no row, and has no row height to count rows by.
    if (!(rowHeight > 0.0F))
        return;
    const float viewport = view->ViewportLength();
    Visual2DNode& content = view->Content();
    const std::size_t pool = static_cast<std::size_t>(std::ceil(viewport / rowHeight)) + SpareRows;
    while (rows_.size() < pool)
        rows_.push_back(CreateRow(content).Id());
    const std::size_t count = RowCount();
    const std::size_t first = FirstRowAt(view->Offset());
    const float width = std::max(ListWidth() - (Scrolls() ? style_.scrollbarThickness : 0.0F), 1.0F);
    const float scale = rowHeight / BaseRowHeight;
    // After a scroll the row under a resting pointer shows another item; that item is the pointed one now.
    if (pointerActive_)
    {
        for (std::size_t slot = 0; slot < rows_.size(); ++slot)
        {
            const Visual2DNode* row = FindChild(content, rows_[slot]);
            const std::size_t position = first + slot;
            if (row == nullptr || !row->IsHovered() || position >= shown_.size())
                continue;
            const std::size_t item = shown_[position];
            active_ = Enabled(item) ? std::optional<std::size_t>{item} : std::nullopt;
        }
    }
    for (std::size_t slot = 0; slot < rows_.size(); ++slot)
    {
        Visual2DNode* row = FindChild(content, rows_[slot]);
        if (row == nullptr)
            continue;
        const std::size_t position = first + slot;
        row->SetVisible(position < count);
        if (position >= count)
            continue;
        row->SetBounds({0.0F, viewport - RowTop(position) - rowHeight, width, rowHeight});
        const bool empty = shown_.empty();
        const std::size_t index = empty ? 0 : shown_[position];
        // The empty row stands for no item: it points at none and chooses none.
        row->GetComponent<PopupRowComponent>()->SetIndex(empty ? items_.size() : index);
        const PopupRowMarks* marks = empty ? nullptr : MarksOf(index);
        const bool enabled = empty || Enabled(index);
        const bool active = !empty && active_ == index;
        const bool checked = marks != nullptr && marks->checked;
        const bool chosen = !empty && (chosen_ == index || checked);
        Fill(*row, active ? style_.activeFill : Color{0.0F, 0.0F, 0.0F, 0.0F});
        Visual2DNode* bar = FindNamed(*row, RowBarName);
        Visual2DNode* checkShort = FindNamed(*row, CheckShortName);
        Visual2DNode* checkLong = FindNamed(*row, CheckLongName);
        Visual2DNode* label = FindNamed(*row, LabelName);
        if (bar == nullptr || checkShort == nullptr)
            continue;
        if (checkLong == nullptr || label == nullptr)
            continue;
        bar->SetVisible(active);
        bar->SetBounds({0.0F, 0.0F, style_.activeBarWidth, rowHeight});
        Fill(*bar, style_.activeBar);
        // A rule is made only for a row that starts a group, so a list without rules (every drop-down) has none.
        const bool starts = position > 0 && std::ranges::find(rulesBefore_, index) != rulesBefore_.end();
        Visual2DNode* rule = FindNamed(*row, RuleName);
        if (rule == nullptr && starts)
            rule = &CreatePanel(*row, {}, RuleName);
        if (rule != nullptr)
        {
            rule->SetVisible(starts);
            // In the middle of the gap above the row, or along the row's top without a gap.
            const float ruleBottom = style_.ruleGap > 0.0F ? rowHeight + (style_.ruleGap - style_.ruleThickness) * 0.5F
                                                           : rowHeight - style_.ruleThickness;
            rule->SetBounds({style_.ruleInset, ruleBottom, std::max(width - style_.ruleInset * 2.0F, 0.0F),
                             style_.ruleThickness});
            Fill(*rule, style_.rule);
        }
        // A check: a short stroke down to the corner, then a long one up to the right.
        const Point corner{CheckCornerX * scale, rowHeight * 0.5F - CheckCornerDrop * scale};
        checkShort->SetVisible(chosen);
        checkLong->SetVisible(chosen);
        Fill(*checkShort, style_.check);
        Fill(*checkLong, style_.check);
        const float shortOffset = CheckShortOffset * scale, longOffset = CheckLongOffset * scale;
        PlaceStroke(*checkShort, {corner.x - shortOffset, corner.y + shortOffset}, CheckShortLength * scale,
                    CheckThickness * scale, -QuarterTurn);
        PlaceStroke(*checkLong, {corner.x + longOffset, corner.y + longOffset}, CheckLongLength * scale,
                    CheckThickness * scale, QuarterTurn);
        // The detail is made only for a row that shows one; the text stops short of it.
        const bool detailed = marks != nullptr && !marks->detail.empty();
        const float textWidth = std::max(width - style_.textLeft - style_.textRight, 1.0F);
        const float detailWidth =
            detailed ? EstimateTextWidth(marks->detail, style_.detail.size, ItemShares) + style_.detailGap : 0.0F;
        const float labelWidth = std::max(textWidth - detailWidth, 1.0F);
        label->SetBounds({style_.textLeft, 0.0F, labelWidth, rowHeight});
        auto& text = *label->GetComponent<TextVisualComponent>();
        if (empty)
            StyleText(text, items_.empty() ? style_.emptyText : style_.noMatchText, style_.empty);
        else
        {
            const ControlTextStyle& look = chosen ? style_.chosenItem : style_.item;
            StyleText(text, ShortenText(items_[index], look.size, labelWidth, ItemShares), look);
        }
        if (!enabled)
            text.SetTextColor(style_.disabledItem);
        Visual2DNode* detail = FindNamed(*row, DetailName);
        if (detail == nullptr && detailed)
        {
            detail = &CreateLabel(*row, {}, L"", DetailName);
            detail->GetComponent<TextVisualComponent>()->SetHorizontalAlignment(TextAlignment::Trailing);
        }
        if (detail != nullptr)
        {
            detail->SetVisible(detailed);
            detail->SetBounds({style_.textLeft, 0.0F, textWidth, rowHeight});
            auto& detailText = *detail->GetComponent<TextVisualComponent>();
            StyleText(detailText, detailed ? marks->detail : std::wstring{}, style_.detail);
            if (!enabled)
                detailText.SetTextColor(style_.disabledItem);
        }
    }
    shownRevision_ = view->Revision();
    rowsDirty_ = false;
}

void PopupListComponent::PointAt(const std::size_t index)
{
    if (index < items_.size() && Enabled(index))
    {
        SetActive(index, false);
        return;
    }
    // Resting on a disabled row (or the empty one) points at nothing, so Enter there chooses nothing.
    pointerActive_ = true;
    if (!active_.has_value())
        return;
    active_.reset();
    rowsDirty_ = true;
    ShowRows();
}

void PopupListComponent::SetActive(const std::size_t index, const bool scrollIntoView)
{
    const std::optional<std::size_t> position = index < items_.size() ? PositionOf(index) : std::nullopt;
    if (!position.has_value() || !Enabled(index))
        return;
    const bool changed = index != active_;
    active_ = index;
    // The pointer points by resting on a row; the keys point by moving, and the list then stops following the pointer.
    pointerActive_ = !scrollIntoView;
    if (scrollIntoView)
    {
        if (auto* view = View())
        {
            const float top = RowTop(*position);
            static_cast<void>(view->ScrollToShow(top, top + style_.rowHeight));
        }
    }
    if (changed)
        rowsDirty_ = true;
    ShowRows();
}

void PopupListComponent::SetChosen(const std::size_t index)
{
    if (index >= items_.size())
        return;
    chosen_ = index;
    SetActive(index, true);
    rowsDirty_ = true;
    ShowRows();
}

void PopupListComponent::SetStyle(PopupListStyle style)
{
    style_ = std::move(style);
    widestText_ = WidestText();
    // The parts take the new lengths when Place builds them again.
    for (const std::optional<NodeId> part : {edge_, view_})
    {
        if (part.has_value())
            static_cast<void>(Owner().RemoveChild(*part));
    }
    edge_.reset();
    view_.reset();
    rows_.clear();
    placedSize_ = {};
    if (auto* panel = Owner().GetComponent<SpriteVisualComponent>())
    {
        panel->SetStyle(StateColors::Solid(style_.panel));
        panel->SetCornerRadius(style_.cornerRadius);
    }
    if (auto* field = SearchComponent())
        field->SetStyle(style_.search);
    rowsDirty_ = true;
}

void PopupListComponent::Choose(const std::size_t index, std::vector<Action>& actions, const std::int64_t timestamp)
{
    if (index >= items_.size() || !Enabled(index))
        return;
    chosen_ = index;
    actions.push_back(Action{opener_, Action::SelectionChanged{index}, timestamp});
    Visual2DNode* root = &Owner();
    while (root->Parent() != nullptr)
        root = root->Parent();
    if (Visual2DNode* opener = root->Find(opener_))
    {
        if (auto* owner = opener->GetComponent<PopupListOwner>())
            owner->OnListChosen(index);
    }
    static_cast<void>(Visual2DOverlayLayer::CloseContaining(Owner()));
}

void PopupListComponent::Dismiss(std::vector<Action>& actions, const std::int64_t timestamp)
{
    actions.push_back(Action{opener_, Action::Dismissed{}, timestamp});
    static_cast<void>(Visual2DOverlayLayer::CloseContaining(Owner()));
}

void PopupListComponent::Update(double)
{
    const auto* view = View();
    if (view == nullptr)
        return;
    if (rowsDirty_ || view->Revision() != shownRevision_)
        ShowRows();
}

bool PopupListComponent::UsesWheel() const noexcept
{
    return true;
}

bool PopupListComponent::AcceptsKeyboardFocus() const noexcept
{
    return true;
}

bool PopupListComponent::ComposesText() const noexcept
{
    return searchArea_.has_value();
}

// The field's own reports (text changed, focus, submit, cancel) stay inside the list: the list answers for it.
void PopupListComponent::OnKeyboardFocusGained(KeyboardContext& context, std::vector<Action>&)
{
    std::vector<Action> inside;
    if (auto* field = SearchComponent())
        field->OnKeyboardFocusGained(context, inside);
}

void PopupListComponent::OnKeyboardFocusLost(const bool commitComposition, KeyboardContext& context, std::vector<Action>&)
{
    std::vector<Action> inside;
    if (auto* field = SearchComponent())
        field->OnKeyboardFocusLost(commitComposition, context, inside);
}

void PopupListComponent::OnKeyboardTurn(KeyboardContext& context, std::vector<Action>&)
{
    std::vector<Action> inside;
    if (auto* field = SearchComponent())
        field->OnKeyboardTurn(context, inside);
}

// The list keeps its keys; other input goes to the search field (a list without one, a menu, drops it). Escape first
// empties a search, then closes.
void PopupListComponent::OnTextInput(const TextInputEvent& event, KeyboardContext& context, std::vector<Action>& actions)
{
    const auto* key = std::get_if<TextInputEvent::EditKey>(&event.kind);
    const bool escapeSearch = key != nullptr && key->virtualKey == KeyEscape && !search_.empty();
    if (escapeSearch)
    {
        if (auto* field = SearchComponent())
            field->SetText({});
        SetSearch({});
        return;
    }
    if (key != nullptr && ListKey(key->virtualKey, search_.empty()))
    {
        HandleKey(key->virtualKey, actions);
        return;
    }
    TextFieldComponent* field = EnsureSearchField(context);
    if (field == nullptr)
        return;
    std::vector<Action> inside;
    field->OnTextInput(event, context, inside);
    // The list, not the field, holds the keyboard.
    context.releaseFocus = false;
    SetSearch(field->ShownText());
}

void PopupListComponent::HandleKey(const std::uint16_t virtualKey, std::vector<Action>& actions)
{
    if (virtualKey == KeyEscape || virtualKey == KeyTab)
    {
        Dismiss(actions, 0);
        return;
    }
    if (shown_.empty())
        return;
    // The pointed item, among the shown ones.
    const std::optional<std::size_t> pointed = active_.has_value() ? PositionOf(*active_) : std::nullopt;
    if (virtualKey == KeyReturn)
    {
        if (pointed.has_value())
            Choose(*active_, actions, 0);
        return;
    }
    const std::size_t last = shown_.size() - 1;
    const auto page = static_cast<std::size_t>(std::max(1.0F, std::floor(style_.visibleRows)));
    // With no row pointed at yet, Down and Page Down start at the first row and Up and Page Up at the last.
    const bool none = !pointed.has_value();
    const std::size_t at = pointed.value_or(0);
    std::optional<std::size_t> target;
    // Toward which end a key looks for a row that can be chosen when its own is disabled.
    int step = 1;
    if (virtualKey == KeyUp)
    {
        target = none ? last : (at > 0 ? at - 1 : 0);
        step = -1;
    }
    else if (virtualKey == KeyDown)
        target = none ? 0 : std::min(at + 1, last);
    else if (virtualKey == KeyHome)
        target = 0;
    else if (virtualKey == KeyEnd)
    {
        target = last;
        step = -1;
    }
    else if (virtualKey == KeyPageUp)
    {
        target = none ? last : (at > page ? at - page : 0);
        step = -1;
    }
    else if (virtualKey == KeyPageDown)
        target = none ? 0 : std::min(at + page, last);
    if (!target.has_value())
        return;
    if (const std::optional<std::size_t> enabled = EnabledNear(*target, step))
        SetActive(shown_[*enabled], true);
}

void PopupListComponent::PlaceSearch(const Rect area)
{
    // The list's node stands at its bounds in the Canvas; the field covers the box from there.
    const Rect list = Owner().Bounds();
    searchArea_ = Rect{area.x - list.x, area.y - list.y, area.width, area.height};
    if (Visual2DNode* field = FindChild(Owner(), searchField_))
        field->SetBounds(*searchArea_);
}

// Made at the first typed text, so opening a list costs no field. It has no collider: a press there reaches the scrim
// and closes the list like a press on the box. The list keeps the keyboard and hands the field its turns.
TextFieldComponent* PopupListComponent::EnsureSearchField(KeyboardContext& context)
{
    if (Visual2DNode* field = FindChild(Owner(), searchField_))
        return field->GetComponent<TextFieldComponent>();
    if (!searchArea_.has_value())
        return nullptr;
    Visual2DNode& field = CreatePanel(Owner(), *searchArea_, SearchName);
    auto& component = field.AddComponent<TextFieldComponent>(style_.search);
    component.SetText({});
    field.SetZIndex(SearchAbove);
    field.SetVisible(false);
    searchField_ = field.Id();
    std::vector<Action> inside;
    component.OnKeyboardFocusGained(context, inside);
    return &component;
}

TextFieldComponent* PopupListComponent::SearchComponent() noexcept
{
    Visual2DNode* field = FindChild(Owner(), searchField_);
    return field != nullptr ? field->GetComponent<TextFieldComponent>() : nullptr;
}

std::optional<NodeId> PopupListComponent::SearchField() const noexcept
{
    return searchField_;
}

const std::wstring& PopupListComponent::Search() const noexcept
{
    return search_;
}

const std::vector<std::size_t>& PopupListComponent::ShownItems() const noexcept
{
    return shown_;
}

// A search points at its first match from the top; a search with no words (empty, or white space only) points at the
// chosen item again, as at opening. A change that keeps the same items leaves the pointed row and the scroll alone.
void PopupListComponent::SetSearch(const std::wstring_view text)
{
    if (text == search_)
        return;
    search_.assign(text);
    std::vector<std::wstring> words = SearchWords(search_);
    // The field shows only while there is something to search: the box's value stays in view under it otherwise.
    if (Visual2DNode* field = FindChild(Owner(), searchField_))
        field->SetVisible(!words.empty());
    if (words == words_)
        return;
    words_ = std::move(words);
    const std::vector<std::size_t> before = shown_;
    Filter();
    if (shown_ == before)
        return;
    pointerActive_ = false;
    // The first enabled match, or the chosen item while it is enabled.
    const std::optional<std::size_t> first = EnabledNear(0, 1);
    if (words_.empty())
        active_ = chosen_.has_value() && Enabled(*chosen_) ? chosen_ : std::nullopt;
    else
        active_ = first.has_value() ? std::optional<std::size_t>{shown_[*first]} : std::nullopt;
    if (auto* view = View())
        view->SetContentLength(ContentLength());
    ShowFrom(active_);
    rowsDirty_ = true;
    ShowRows();
}

// Scrolls to item: a few rows below the top unfiltered (as a list opens), at the top while a search filters.
void PopupListComponent::ShowFrom(const std::optional<std::size_t> item)
{
    auto* view = View();
    if (view == nullptr)
        return;
    const std::optional<std::size_t> at = item.has_value() ? PositionOf(*item) : std::nullopt;
    const float above = words_.empty() ? RowsAboveChosen * style_.rowHeight : 0.0F;
    static_cast<void>(view->SetOffset(RowTop(at.value_or(0)) - above));
}

void PopupListComponent::Filter()
{
    shown_.clear();
    if (words_.empty())
    {
        shown_.resize(items_.size());
        for (std::size_t index = 0; index < shown_.size(); ++index)
            shown_[index] = index;
        return;
    }
    if (folded_.size() != items_.size())
    {
        folded_.clear();
        folded_.reserve(items_.size());
        for (const auto& item : items_)
            folded_.push_back(SearchFold(item));
    }
    for (std::size_t index = 0; index < folded_.size(); ++index)
    {
        if (ContainsSearchWords(folded_[index], words_))
            shown_.push_back(index);
    }
}

OverlayPolicy PopupListPolicy() noexcept
{
    OverlayPolicy policy;
    policy.tier = OverlayTier::Popup;
    policy.outsidePress = OutsidePress::Dismisses;
    policy.exclusiveInTier = true;
    policy.confinesKeyboard = true;
    return policy;
}

std::unique_ptr<Visual2DNode> CreatePopupList(NodeIdSource& ids, PopupListStyle style, std::vector<std::wstring> items,
                                              const std::optional<std::size_t> chosen, const NodeId opener,
                                              std::string name)
{
    auto node = std::make_unique<Visual2DNode>(ids, std::move(name));
    node->AddComponent<SpriteVisualComponent>();
    Fill(*node, style.panel);
    node->GetComponent<SpriteVisualComponent>()->SetCornerRadius(style.cornerRadius);
    node->AddComponent<RectangleCollider2DComponent>();
    node->AddComponent<PopupListComponent>(std::move(style), std::move(items), chosen, opener);
    return node;
}

} // namespace PhantomCore

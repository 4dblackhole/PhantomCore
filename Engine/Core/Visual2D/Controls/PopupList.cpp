#include "Visual2D/Controls/PopupList.h"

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
    constexpr char RuleName[] = "Rule";
    // Width estimates of list items before they are measured.
    constexpr GlyphShares ItemShares{1.0F, 0.3F, 0.58F};
    // Letters typed within this many seconds of each other make one prefix.
    constexpr double TypeAheadSeconds = 1.0;
    // The check's strokes and place, for the 34-unit row the style's defaults use; they grow with the row.
    constexpr float BaseRowHeight = 34.0F;
    constexpr float CheckCornerX = 16.0F, CheckCornerDrop = 3.0F;
    constexpr float CheckShortLength = 6.0F, CheckLongLength = 11.0F, CheckThickness = 2.0F;
    // The strokes' centres from the corner: the short one up and left of it, the long one up and right.
    constexpr float CheckShortOffset = 2.0F, CheckLongOffset = 3.5F;
    // A list opens with its chosen row this many rows below its top.
    constexpr float RowsAboveChosen = 3.0F;
    // Type-ahead takes letters of the Basic Multilingual Plane, where a towlower case fold applies.
    constexpr char32_t LastFoldedCodePoint = 0xFFFF;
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

    [[nodiscard]] bool StartsWithFolded(const std::wstring_view text, const std::wstring_view prefix) noexcept
    {
        if (text.size() < prefix.size())
            return false;
        for (std::size_t i = 0; i < prefix.size(); ++i)
        {
            if (std::towlower(text[i]) != std::towlower(prefix[i]))
                return false;
        }
        return true;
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
                list->SetActive(index_, false);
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
                          &scaled.cornerRadius, &scaled.ruleGap})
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

std::size_t PopupListComponent::RowCount() const noexcept
{
    return std::max<std::size_t>(items_.size(), 1);
}

// Before it is placed, by the style's rows in view; once placed, by the room it was given.
bool PopupListComponent::Scrolls() const noexcept
{
    const float rows = static_cast<float>(RowCount());
    if (placedSize_.height <= 0.0F)
        return rows > style_.visibleRows;
    return ContentLength() > placedSize_.height - style_.padding * 2.0F;
}

std::size_t PopupListComponent::RulesThrough(const std::size_t index) const noexcept
{
    return static_cast<std::size_t>(std::ranges::count_if(
        rulesBefore_, [index](const std::size_t row) { return row > 0 && row <= index; }));
}

float PopupListComponent::RowTop(const std::size_t index) const noexcept
{
    const float rules = style_.ruleGap > 0.0F ? static_cast<float>(RulesThrough(index)) : 0.0F;
    return static_cast<float>(index) * style_.rowHeight + rules * style_.ruleGap;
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

float PopupListComponent::PreferredWidth(const float minimum) const noexcept
{
    const float bar = Scrolls() ? style_.scrollbarThickness : 0.0F;
    float widest = minimum;
    for (const auto& item : items_)
    {
        const float text = EstimateTextWidth(item, style_.item.size, ItemShares);
        widest = std::max(widest, text + style_.textLeft + style_.textRight + bar);
    }
    return std::min(widest, std::max(style_.maximumWidth, minimum));
}

float PopupListComponent::PreferredHeight() const noexcept
{
    // Every row with its gaps while they fit in the rows in view, else the rows in view.
    const bool fits = static_cast<float>(RowCount()) <= style_.visibleRows;
    const float content = fits ? ContentLength() : style_.visibleRows * style_.rowHeight;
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
    if (first)
        static_cast<void>(
            view->SetOffset(RowTop(chosen_.value_or(0)) - RowsAboveChosen * style_.rowHeight));
    rowsDirty_ = true;
    ShowRows();
}

void PopupListComponent::ShowRows()
{
    auto* view = View();
    if (view == nullptr)
        return;
    const float rowHeight = style_.rowHeight;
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
            const std::size_t index = first + slot;
            if (row != nullptr && row->IsHovered() && index < items_.size())
                active_ = index;
        }
    }
    for (std::size_t slot = 0; slot < rows_.size(); ++slot)
    {
        Visual2DNode* row = FindChild(content, rows_[slot]);
        if (row == nullptr)
            continue;
        const std::size_t index = first + slot;
        row->SetVisible(index < count);
        if (index >= count)
            continue;
        row->SetBounds({0.0F, viewport - RowTop(index) - rowHeight, width, rowHeight});
        row->GetComponent<PopupRowComponent>()->SetIndex(index);
        const bool empty = items_.empty();
        const bool active = !empty && active_ == index;
        const bool chosen = !empty && chosen_ == index;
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
        const bool starts = index > 0 && std::ranges::find(rulesBefore_, index) != rulesBefore_.end();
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
        label->SetBounds({style_.textLeft, 0.0F, std::max(width - style_.textLeft - style_.textRight, 1.0F), rowHeight});
        auto& text = *label->GetComponent<TextVisualComponent>();
        if (empty)
            StyleText(text, style_.emptyText, style_.empty);
        else
            StyleText(text, items_[index], chosen ? style_.chosenItem : style_.item);
    }
    shownRevision_ = view->Revision();
    rowsDirty_ = false;
}

void PopupListComponent::SetActive(const std::size_t index, const bool scrollIntoView)
{
    if (index >= items_.size())
        return;
    const bool changed = index != active_;
    active_ = index;
    // The pointer points by resting on a row; the keys point by moving, and the list then stops following the pointer.
    pointerActive_ = !scrollIntoView;
    if (scrollIntoView)
    {
        if (auto* view = View())
        {
            const float top = RowTop(index);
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
    rowsDirty_ = true;
}

void PopupListComponent::Choose(const std::size_t index, std::vector<Action>& actions, const std::int64_t timestamp)
{
    if (index >= items_.size())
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

void PopupListComponent::Update(const double elapsedSeconds)
{
    clock_ += elapsedSeconds;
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

void PopupListComponent::OnTextInput(const TextInputEvent& event, KeyboardContext&, std::vector<Action>& actions)
{
    if (const auto* key = std::get_if<TextInputEvent::EditKey>(&event.kind))
        HandleKey(key->virtualKey, actions);
    else if (const auto* character = std::get_if<TextInputEvent::Character>(&event.kind))
    {
        if (character->codePoint <= LastFoldedCodePoint)
            FindTyped(std::wstring(1, static_cast<wchar_t>(character->codePoint)));
    }
    else if (const auto* commit = std::get_if<TextInputEvent::CompositionCommit>(&event.kind))
        FindTyped(commit->text);
}

void PopupListComponent::HandleKey(const std::uint16_t virtualKey, std::vector<Action>& actions)
{
    if (virtualKey == KeyEscape || virtualKey == KeyTab)
    {
        Dismiss(actions, 0);
        return;
    }
    if (items_.empty())
        return;
    if (virtualKey == KeyReturn)
    {
        if (active_.has_value())
            Choose(*active_, actions, 0);
        return;
    }
    const std::size_t last = items_.size() - 1;
    const auto page = static_cast<std::size_t>(std::max(1.0F, std::floor(style_.visibleRows)));
    // With no row pointed at yet, Down and Page Down start at the first row and Up and Page Up at the last.
    const bool none = !active_.has_value();
    const std::size_t at = active_.value_or(0);
    std::optional<std::size_t> target;
    if (virtualKey == KeyUp)
        target = none ? last : (at > 0 ? at - 1 : 0);
    else if (virtualKey == KeyDown)
        target = none ? 0 : std::min(at + 1, last);
    else if (virtualKey == KeyHome)
        target = 0;
    else if (virtualKey == KeyEnd)
        target = last;
    else if (virtualKey == KeyPageUp)
        target = none ? last : (at > page ? at - page : 0);
    else if (virtualKey == KeyPageDown)
        target = none ? 0 : std::min(at + page, last);
    if (target.has_value())
        SetActive(*target, true);
}

// Text typed within a second of the last makes one prefix (a committed composition counts whole); the same single
// letter again moves on to the next item that starts with it. A prefix that no item has starts again from the text
// just typed.
void PopupListComponent::FindTyped(const std::wstring_view text)
{
    if (items_.empty() || text.empty())
        return;
    std::wstring folded;
    for (const wchar_t character : text)
        folded.push_back(static_cast<wchar_t>(std::towlower(static_cast<wint_t>(character))));
    if (clock_ - typedAt_ > TypeAheadSeconds)
        typed_.clear();
    typedAt_ = clock_;
    typed_ += folded;
    const wchar_t first = typed_.front();
    const bool sameLetter = std::ranges::all_of(typed_, [first](const wchar_t typed) { return typed == first; });
    // From the pointed row, or from the top when none is.
    const std::size_t at = active_.value_or(0);
    if (!sameLetter && FindFrom(at, typed_))
        return;
    if (!sameLetter)
        typed_ = folded;
    const bool single = typed_.size() == 1 || sameLetter;
    const std::size_t next = active_.has_value() ? at + 1 : 0;
    static_cast<void>(FindFrom(single ? next : at, single ? std::wstring(1, typed_.front()) : typed_));
}

// Points at the first item from start on (wrapping) that starts with prefix; false when none does.
bool PopupListComponent::FindFrom(const std::size_t start, const std::wstring_view prefix)
{
    const std::size_t count = items_.size();
    for (std::size_t step = 0; step < count; ++step)
    {
        const std::size_t index = (start + step) % count;
        if (StartsWithFolded(items_[index], prefix))
        {
            SetActive(index, true);
            return true;
        }
    }
    return false;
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

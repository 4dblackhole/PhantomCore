#include "Visual2D/Controls/Tooltip.h"

#include "Text/TextWrap.h"
#include "Visual2D/Visual2DCanvas.h"
#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DInputRouter.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <numbers>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char RootName[] = "Tooltip";
    constexpr char ArrowName[] = "Tooltip.Arrow";
    constexpr char PlateName[] = "Tooltip.Plate";
    constexpr char LabelName[] = "Tooltip.Label";
    constexpr char NoteName[] = "Tooltip.Note";
    constexpr char KeyName[] = "Tooltip.Key";
    constexpr char KeyLineName[] = "Line";
    constexpr char KeyTextName[] = "Text";
    constexpr char JoinName[] = "Tooltip.Join";
    constexpr char BandName[] = "Tooltip.Band";
    constexpr char BandTextName[] = "Text";
    constexpr float QuarterTurn = std::numbers::pi_v<float> * 0.25F;
    // Width estimates of hint text before it is measured.
    constexpr GlyphShares HintShares{1.0F, 0.3F, 0.58F};
    // A label edge's room around the label's measured width.
    constexpr float LabelSlack = 2.0F;

    [[nodiscard]] OverlayPolicy HintPolicy() noexcept
    {
        OverlayPolicy policy;
        policy.tier = OverlayTier::Hint;
        policy.outsidePress = OutsidePress::PassesThrough;
        return policy;
    }

    void Fill(Visual2DNode& node, const Color color)
    {
        if (auto* sprite = node.GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(StateColors::Solid(color));
    }

    Visual2DNode& AddText(Visual2DNode& parent, const std::wstring& text, const ControlTextStyle& style,
                          const float size, const char* name)
    {
        Visual2DNode& node = CreateLabel(parent, {}, text, name);
        auto& visual = *node.GetComponent<TextVisualComponent>();
        visual.SetFont(style.fonts.For(text));
        visual.SetFontSize(size);
        visual.SetFontWeight(style.weight);
        visual.SetTextColor(style.color);
        return node;
    }

    // The renderer's width of the node's text once measured, the estimate before that.
    [[nodiscard]] float TextWidth(const Visual2DNode& node, const float size) noexcept
    {
        const auto* text = node.GetComponent<TextVisualComponent>();
        if (text == nullptr)
            return 0.0F;
        if (const auto measured = text->MeasuredSize())
            return measured->width;
        return EstimateTextWidth(text->Text(), size, HintShares);
    }

    // The widths of the texts in node as the renderer measured them, added up (0 for one it did not measure yet).
    [[nodiscard]] float MeasuredWidths(const Visual2DNode& node) noexcept
    {
        const auto* text = node.GetComponent<TextVisualComponent>();
        const std::optional<Size> measured = text != nullptr ? text->MeasuredSize() : std::nullopt;
        float widths = measured.has_value() ? measured->width : 0.0F;
        for (const auto& child : node.Children())
            widths += MeasuredWidths(*child);
        return widths;
    }

    [[nodiscard]] Visual2DNode* Named(Visual2DNode& parent, const std::string_view name) noexcept
    {
        for (const auto& child : parent.Children())
        {
            if (child->Name() == name)
                return child.get();
        }
        return nullptr;
    }

    [[nodiscard]] bool Holds(const Visual2DNode& owner, const NodeId id) noexcept
    {
        for (const Visual2DNode* at = owner.Parent(); at != nullptr; at = at->Parent())
        {
            if (at->Id() == id)
                return true;
        }
        return false;
    }

    // A press, a wheel turn or a key in this update.
    [[nodiscard]] bool Dismisses(const InputState& input) noexcept
    {
        if (input.MouseWheelDelta() != 0.0F)
            return true;
        return std::ranges::any_of(input.Events(), [](const InputEvent& event) {
            const InputEventType type = event.Type();
            return type == InputEventType::MouseButtonPressed || type == InputEventType::KeyPressed;
        });
    }
}

bool operator==(const TooltipBand& left, const TooltipBand& right) noexcept
{
    const auto same = [](const Color& one, const Color& other) noexcept {
        const bool redGreen = one.red == other.red && one.green == other.green;
        return redGreen && one.blue == other.blue && one.alpha == other.alpha;
    };
    const bool textColors = left.textColor.has_value() == right.textColor.has_value() &&
                            (!left.textColor.has_value() || same(*left.textColor, *right.textColor));
    return left.text == right.text && same(left.fill, right.fill) && textColors;
}

bool TooltipContent::Empty() const noexcept
{
    const bool row = !label.empty() || !note.empty();
    return !row && keys.empty() && bands.empty();
}

Tooltip::Tooltip(Visual2DCanvas& canvas, TooltipStyle style) : canvas_(canvas), style_(std::move(style))
{
}

Tooltip::~Tooltip()
{
    Hide();
}

void Tooltip::Set(const Visual2DNode& target, TooltipContent content)
{
    const NodeId id = target.Id();
    if (content.Empty())
    {
        if (hints_.erase(id) + lines_.erase(id) != 0)
            ++hintRevision_;
        if (armed_ == id)
            Hide();
        return;
    }
    const auto known = hints_.find(id);
    if (known != hints_.end() && known->second == content)
        return;
    const bool shownHere = IsShown() && armed_ == id;
    hints_.insert_or_assign(id, std::move(content));
    ++hintRevision_;
    if (shownHere)
        Show();
}

void Tooltip::SetLine(const Visual2DNode& line, TooltipContent content)
{
    const bool empty = content.Empty();
    Set(line, std::move(content));
    if (!empty && lines_.insert(line.Id()).second)
        ++hintRevision_;
}

const Visual2DNode* Tooltip::ResolveTarget(const Visual2DInputRouter& pointer) const
{
    const std::optional<NodeId> hovered = pointer.HoveredNode();
    if (!hovered.has_value())
        return nullptr;
    for (const Visual2DNode* node = canvas_->FindNode(*hovered); node != nullptr; node = node->Parent())
    {
        const NodeId id = node->Id();
        if (!lines_.contains(id) && hints_.contains(id))
            return node;
    }
    const std::optional<Point> position = pointer.PointerPosition();
    return position.has_value() ? ResolveLine(*hovered, *position) : nullptr;
}

const Visual2DNode* Tooltip::ResolveLine(const NodeId hovered, const Point pointer) const
{
    for (const NodeId id : lines_)
    {
        const Visual2DNode* line = canvas_->FindNode(id);
        if (line == nullptr || !line->IsVisible())
            continue;
        // The pointed control must hold the line, so a control drawn over it hides its hint.
        if (line->BoundsInCanvas().Contains(pointer) && Holds(*line, hovered))
            return line;
    }
    return nullptr;
}

Tooltip::Place Tooltip::PlaceOf(const Visual2DNode& node)
{
    return {node.BoundsInCanvas(), node.IsVisible()};
}

bool Tooltip::FollowTarget(const Visual2DInputRouter& pointer, const bool enabled)
{
    const auto stands = [this] {
        const Place now = PlaceOf(*target_);
        const Rect& at = now.bounds;
        const Rect& was = targetPlace_.bounds;
        const bool there = at.x == was.x && at.y == was.y && now.visible == targetPlace_.visible;
        return there && at.width == was.width && at.height == was.height;
    };
    const Seen now{pointer.HitTestRevision(), canvas_->Root().NodeIds().Removals(), hintRevision_, enabled};
    if (seen_ == now && (target_ == nullptr || stands()))
        return false;
    seen_ = now;
    target_ = enabled ? ResolveTarget(pointer) : nullptr;
    targetPlace_ = target_ != nullptr ? PlaceOf(*target_) : Place{};
    return true;
}

void Tooltip::Update(const InputState& input, const Visual2DInputRouter& pointer, const bool enabled)
{
    clock_ = pointer.ClockSeconds();
    // The layer may have closed the plate (its target left the tree, or the Scene closed every overlay).
    if (overlay_.has_value() && Plate() == nullptr)
        Hide();
    const bool changed = FollowTarget(pointer, enabled);
    const std::optional<NodeId> target = target_ != nullptr ? std::optional<NodeId>{target_->Id()} : std::nullopt;
    // A press, the wheel or a key hides the hint until the pointer moves to another control.
    if (Dismisses(input))
    {
        Hide();
        dismissed_ = target;
        return;
    }
    if (target != dismissed_)
        dismissed_.reset();
    if (!target.has_value() || target == dismissed_)
    {
        Hide();
        return;
    }
    if (target != armed_)
    {
        Hide();
        armed_ = target;
        const bool warm = hiddenAt_.has_value() && clock_ - *hiddenAt_ < style_.warmSeconds;
        waitSeconds_ = warm ? style_.warmDelaySeconds : style_.delaySeconds;
        // The time that brought the pointer here counts, as in the router's Dwell events.
        armedAt_ = clock_ - pointer.ElapsedInLastProcess();
    }
    if (!IsShown())
    {
        if (clock_ - armedAt_ >= waitSeconds_)
            Show();
        return;
    }
    // The control may have moved (scrolling), and the first frame used estimated text widths.
    const Visual2DNode* const plate = Plate();
    if (changed || plate == nullptr || MeasuredWidths(*plate) != shownWidths_)
        Layout();
}

void Tooltip::Hide() noexcept
{
    if (overlay_.has_value())
    {
        hiddenAt_ = clock_;
        static_cast<void>(canvas_->Overlays().Close(*overlay_));
    }
    overlay_.reset();
    armed_.reset();
}

void Tooltip::Clear() noexcept
{
    Hide();
    hints_.clear();
    lines_.clear();
    ++hintRevision_;
    dismissed_.reset();
}

bool Tooltip::IsShown() const noexcept
{
    return overlay_.has_value() && canvas_->Overlays().IsOpen(*overlay_);
}

std::optional<NodeId> Tooltip::ShownTarget() const noexcept
{
    return IsShown() ? armed_ : std::nullopt;
}

std::optional<Rect> Tooltip::PlateBounds() const noexcept
{
    if (!overlay_.has_value())
        return std::nullopt;
    const Visual2DNode* content = canvas_->Overlays().Content(*overlay_);
    return content != nullptr ? std::optional<Rect>(content->BoundsInCanvas()) : std::nullopt;
}

std::size_t Tooltip::HintCount() const noexcept
{
    return hints_.size();
}

Visual2DNode* Tooltip::Plate() noexcept
{
    return overlay_.has_value() ? canvas_->Overlays().Content(*overlay_) : nullptr;
}

void Tooltip::Show()
{
    const auto hint = armed_.has_value() ? hints_.find(*armed_) : hints_.end();
    if (hint == hints_.end())
    {
        Hide();
        return;
    }
    Build(hint->second);
}

void Tooltip::Build(const TooltipContent& content)
{
    const NodeId target = *armed_;
    if (overlay_.has_value())
        static_cast<void>(canvas_->Overlays().Close(*overlay_));
    overlay_.reset();
    const TooltipScale& scale = content.large ? style_.large : style_.regular;
    auto root = std::make_unique<Visual2DNode>(canvas_->Root().NodeIds(), RootName);
    Visual2DNode& arrow = CreatePanel(*root, {0.0F, 0.0F, style_.arrowSize, style_.arrowSize}, ArrowName);
    Fill(arrow, style_.plate);
    arrow.SetPivot({0.5F, 0.5F});
    arrow.Transform().SetRotationRollPitchYaw(0.0F, 0.0F, QuarterTurn);
    Fill(CreatePanel(*root, {}, PlateName), style_.plate);
    // A label alone breaks into lines at the plate's width.
    const bool alone = content.keys.empty() && content.note.empty();
    const float textWidth = scale.maximumWidth - style_.paddingX * 2.0F;
    if (!content.label.empty())
    {
        const std::wstring shown =
            alone ? WrapText(content.label, scale.textSize, textWidth, HintShares) : content.label;
        static_cast<void>(AddText(*root, shown, style_.label, scale.textSize, LabelName));
    }
    if (!content.note.empty())
        static_cast<void>(AddText(*root, content.note, style_.note, scale.textSize, NoteName));
    for (const TooltipKey& key : content.keys)
    {
        if (key.joinBefore != TooltipJoin::None)
        {
            const bool chord = key.joinBefore == TooltipJoin::Chord;
            const std::wstring& text = chord ? style_.chordJoin : style_.alternativeJoin;
            Visual2DNode& join = AddText(*root, text, style_.join, style_.join.size, JoinName);
            join.SetSize({chord ? style_.chordJoinWidth : style_.alternativeJoinWidth, 0.0F});
            join.GetComponent<TextVisualComponent>()->SetHorizontalAlignment(TextAlignment::Center);
        }
        Visual2DNode& chip = CreatePanel(*root, {}, KeyName);
        Fill(chip, style_.keyFill);
        Fill(CreatePanel(chip, {}, KeyLineName), style_.keyLine);
        Visual2DNode& text = AddText(chip, key.text, style_.key, style_.key.size, KeyTextName);
        text.GetComponent<TextVisualComponent>()->SetHorizontalAlignment(TextAlignment::Center);
    }
    for (const TooltipBand& band : content.bands)
    {
        Visual2DNode& node = CreatePanel(*root, {}, BandName);
        Fill(node, band.fill);
        auto& text = *AddText(node, band.text, style_.band, style_.band.size, BandTextName)
                          .GetComponent<TextVisualComponent>();
        text.SetHorizontalAlignment(TextAlignment::Center);
        if (band.textColor.has_value())
            text.SetTextColor(*band.textColor);
    }
    overlay_ = canvas_->Overlays().Open(target, std::move(root), HintPolicy());
    if (*overlay_ == 0)
    {
        // No layer to open into: try again after the delay, not every frame.
        overlay_.reset();
        armedAt_ = clock_;
        waitSeconds_ = style_.delaySeconds;
        return;
    }
    shownLarge_ = content.large;
    shownSide_ = content.side;
    Layout();
}

void Tooltip::Layout()
{
    Visual2DNode* root = Plate();
    const Visual2DNode* target = armed_.has_value() ? canvas_->FindNode(*armed_) : nullptr;
    if (root == nullptr || target == nullptr)
    {
        Hide();
        return;
    }
    shownWidths_ = MeasuredWidths(*root);
    const TooltipScale& scale = shownLarge_ ? style_.large : style_.regular;
    Visual2DNode* label = Named(*root, LabelName);
    Visual2DNode* note = Named(*root, NoteName);
    const float labelWidth = label != nullptr ? TextWidth(*label, scale.textSize) : 0.0F;
    const float noteWidth = note != nullptr ? TextWidth(*note, scale.textSize) : 0.0F;
    // The chips and the joins between them, in order.
    float keysWidth = 0.0F;
    bool hasKeys = false;
    for (const auto& child : root->Children())
    {
        if (child->Name() == KeyName)
        {
            const Visual2DNode* text = Named(*child, KeyTextName);
            const float width = text != nullptr ? TextWidth(*text, style_.key.size) : 0.0F;
            keysWidth += std::max(style_.keyMinimumWidth, width + style_.keyPadding * 2.0F);
            hasKeys = true;
        }
        else if (child->Name() == JoinName)
            keysWidth += child->NodeSize().width;
    }
    // The widest band and how many there are.
    float bandsWidth = 0.0F;
    std::size_t bands = 0;
    for (const auto& child : root->Children())
    {
        if (child->Name() != BandName)
            continue;
        const Visual2DNode* text = Named(*child, BandTextName);
        const float measured = text != nullptr ? TextWidth(*text, style_.band.size) : 0.0F;
        bandsWidth = std::max({bandsWidth, style_.bandMinimumWidth, measured + style_.bandPadding * 2.0F});
        ++bands;
    }
    float rowWidth = labelWidth;
    if (note != nullptr)
        rowWidth += (rowWidth > 0.0F ? style_.gap : 0.0F) + noteWidth;
    if (hasKeys)
        rowWidth += (rowWidth > 0.0F ? style_.gap : 0.0F) + keysWidth;
    const float width = std::min(scale.maximumWidth, std::max(rowWidth, bandsWidth) + style_.paddingX * 2.0F);
    const auto* labelText = label != nullptr ? label->GetComponent<TextVisualComponent>() : nullptr;
    // The label's lines: broken at the plate's width when alone, or its own line breaks beside a note.
    const auto lines = labelText != nullptr ? std::ranges::count(labelText->Text(), L'\n') + 1 : 1;
    const float textHeight = scale.lineHeight * static_cast<float>(lines);
    // From the top: the row of label, note and keys with the padding above and below it (only the padding above
    // without a row), the bands, and the padding under them.
    const bool hasRow = label != nullptr || note != nullptr || hasKeys;
    const float rowHeight = hasKeys ? style_.keyHeight : textHeight;
    const float rowSlot = hasRow ? rowHeight + style_.paddingY * 2.0F : style_.paddingY;
    const float bandsHeight = style_.bandHeight * static_cast<float>(bands);
    const float height = rowSlot + bandsHeight + (bands > 0 ? style_.paddingY : 0.0F);

    const Size canvas = canvas_->LogicalSize();
    const Rect bounds = target->BoundsInCanvas();
    const float lowest = -canvas.height * 0.5F + style_.margin;
    const float leftmost = -canvas.width * 0.5F + style_.margin;
    float left = 0.0F, bottom = 0.0F;
    Point arrow{};
    const float rightLeft = bounds.x + bounds.width + style_.offset;
    const bool right = shownSide_ == TooltipSide::Right && rightLeft + width <= canvas.width * 0.5F - style_.margin;
    if (right)
    {
        // Beside the control, centred on it and kept on screen; the arrow points left at the control.
        const float middle = bounds.y + bounds.height * 0.5F;
        left = rightLeft;
        const float highest = std::max(canvas.height * 0.5F - height - style_.margin, lowest);
        bottom = std::clamp(middle - height * 0.5F, lowest, highest);
        // A plate lower than two arrows keeps its arrow at its middle (the clamp's range is never inverted).
        const float arrowLow = std::min(style_.arrowSize, height * 0.5F);
        arrow = {0.0F, std::clamp(middle - bottom, arrowLow, height - arrowLow)};
    }
    else
    {
        // Under the control unless that leaves the screen; the arrow points at the control's centre.
        const float centre = bounds.x + bounds.width * 0.5F;
        bottom = bounds.y - style_.offset - height;
        const bool above = bottom < lowest;
        if (above)
            bottom = bounds.y + bounds.height + style_.offset;
        const float rightmost = std::max(canvas.width * 0.5F - width - style_.margin, leftmost);
        left = std::clamp(centre - width * 0.5F, leftmost, rightmost);
        const float arrowLeft = std::min(style_.arrowSize, width * 0.5F);
        arrow = {std::clamp(centre - left, arrowLeft, width - arrowLeft), above ? 0.0F : height};
    }
    root->SetBounds({left, bottom, width, height});
    if (Visual2DNode* plate = Named(*root, PlateName))
        plate->SetBounds({0.0F, 0.0F, width, height});
    if (Visual2DNode* point = Named(*root, ArrowName))
        point->SetPosition(arrow);

    // The row's slot starts at its bottom, which is also the top of the bands.
    const float rowBottom = height - rowSlot;
    float x = style_.paddingX;
    if (label != nullptr)
    {
        label->SetBounds({x, rowBottom, labelWidth + LabelSlack, rowSlot});
        x += labelWidth + style_.gap;
    }
    if (note != nullptr)
    {
        note->SetBounds({x, rowBottom, noteWidth + LabelSlack, rowSlot});
        x += noteWidth + style_.gap;
    }
    const float bandWidth = width - style_.paddingX * 2.0F;
    float bandBottom = rowBottom;
    for (const auto& child : root->Children())
    {
        if (child->Name() == KeyName)
        {
            Visual2DNode* text = Named(*child, KeyTextName);
            const float measured = text != nullptr ? TextWidth(*text, style_.key.size) : 0.0F;
            const float chip = std::max(style_.keyMinimumWidth, measured + style_.keyPadding * 2.0F);
            child->SetBounds({x, rowBottom + style_.paddingY, chip, style_.keyHeight});
            if (Visual2DNode* line = Named(*child, KeyLineName))
                line->SetBounds({0.0F, 0.0F, chip, style_.keyLineThickness});
            if (text != nullptr)
                text->SetBounds({0.0F, 0.0F, chip, style_.keyHeight});
            x += chip;
        }
        else if (child->Name() == JoinName)
        {
            const float join = child->NodeSize().width;
            child->SetBounds({x, rowBottom, join, rowSlot});
            x += join;
        }
        else if (child->Name() == BandName)
        {
            bandBottom -= style_.bandHeight;
            child->SetBounds({style_.paddingX, bandBottom, bandWidth, style_.bandHeight});
            if (Visual2DNode* text = Named(*child, BandTextName))
                text->SetBounds({0.0F, 0.0F, bandWidth, style_.bandHeight});
        }
    }
}

} // namespace PhantomCore

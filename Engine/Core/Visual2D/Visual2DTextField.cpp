#include "Visual2D/Visual2DTextField.h"

#include "Text/TextBoundaries.h"
#include "Text/TextEditCommands.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <variant>


namespace PhantomCore
{
namespace
{
    // Every number of this many decimal digits fits a 64-bit integer.
    constexpr std::size_t MaximumIntegerDigits = 18;
    constexpr std::int64_t DecimalBase = 10;

    // The whole of text as a decimal integer (an optional leading '-'); empty for anything else.
    [[nodiscard]] std::optional<std::int64_t> ParseInteger(const std::wstring_view text) noexcept
    {
        const bool negative = !text.empty() && text.front() == L'-';
        const std::wstring_view digits = negative ? text.substr(1) : text;
        if (digits.empty() || digits.size() > MaximumIntegerDigits)
            return std::nullopt;
        std::int64_t value = 0;
        for (const wchar_t digit : digits)
        {
            if (digit < L'0' || digit > L'9')
                return std::nullopt;
            value = value * DecimalBase + (digit - L'0');
        }
        return negative ? -value : value;
    }

    // The caret and the selection band are this many font sizes high (clipped to the field).
    constexpr float CaretHeightScale = 1.25F;
    // An empty text has one place for the caret, at the start of the line.
    constexpr std::array<CaretStop, 1> EmptyTextStops{};

    template <class... Handlers>
    struct Overloaded : Handlers...
    {
        using Handlers::operator()...;
    };
    template <class... Handlers>
    Overloaded(Handlers...) -> Overloaded<Handlers...>;

    [[nodiscard]] VisualStyle SolidStyle(const Color color) noexcept
    {
        return {color, color, color, color};
    }

    [[nodiscard]] Visual2DNode* FindChild(Visual2DNode& parent, const NodeId id) noexcept
    {
        for (const auto& child : parent.Children())
        {
            if (child->Id() == id)
                return child.get();
        }
        return nullptr;
    }

    [[nodiscard]] Visual2DNode& CreatePart(Visual2DNode& parent, std::string name)
    {
        Visual2DNode& node = parent.CreateChild(std::move(name));
        node.AddComponent<SpriteVisualComponent>();
        return node;
    }

    [[nodiscard]] TextVisualComponent& CreateTextPart(Visual2DNode& parent, std::string name)
    {
        Visual2DNode& node = parent.CreateChild(std::move(name));
        return node.AddComponent<TextVisualComponent>();
    }

    void SetPartColor(Visual2DNode& node, const Color color) noexcept
    {
        if (auto* sprite = node.GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(SolidStyle(color));
    }

    // Shows node at bounds, or hides it.
    void PlacePart(Visual2DNode& node, const std::optional<Rect> bounds)
    {
        node.SetVisible(bounds.has_value());
        if (bounds.has_value())
            node.SetBounds(*bounds);
    }

    [[nodiscard]] TextFieldRules Limited(TextFieldRules rules) noexcept
    {
        rules.maxLength = std::min(rules.maxLength, MaximumDrawnTextUnits);
        return rules;
    }
}

TextFieldComponent::TextFieldComponent(TextFieldStyle style, TextFieldRules rules)
    : buffer_(Limited(std::move(rules))), style_(std::move(style))
{
}

std::wstring_view TextFieldComponent::Text() const noexcept
{
    return buffer_.Text();
}

std::wstring_view TextFieldComponent::ShownText() const noexcept
{
    return shown_;
}

void TextFieldComponent::SetText(const std::wstring_view text)
{
    buffer_.SetText(text);
    ShowText();
}

std::wstring_view TextFieldComponent::Placeholder() const noexcept
{
    return placeholder_;
}

void TextFieldComponent::SetPlaceholder(std::wstring placeholder)
{
    placeholder_ = std::move(placeholder);
    TextVisualComponent& shown = EnsureParts().placeholder;
    shown.SetFont(FontFor(placeholder_));
    shown.SetText(placeholder_);
}

const TextFieldStyle& TextFieldComponent::Style() const noexcept
{
    return style_;
}

void TextFieldComponent::SetStyle(TextFieldStyle style)
{
    style_ = std::move(style);
    Parts parts = EnsureParts();
    ApplyStyle(parts);
    Layout();
}

const TextFieldRules& TextFieldComponent::Rules() const noexcept
{
    return buffer_.Rules();
}

void TextFieldComponent::SetRules(TextFieldRules rules)
{
    buffer_.SetRules(Limited(std::move(rules)));
    ShowText();
}

void TextFieldComponent::SelectAll()
{
    static_cast<void>(buffer_.SelectAll({}));
    RestartBlink();
    ShowText();
}

bool TextFieldComponent::HasKeyboardFocus() const noexcept
{
    return focused_;
}

bool TextFieldComponent::IsComposing() const noexcept
{
    return buffer_.Composition().has_value();
}

std::size_t TextFieldComponent::Caret() const noexcept
{
    return buffer_.Caret();
}

std::size_t TextFieldComponent::SelectionStart() const noexcept
{
    return buffer_.SelectionStart();
}

std::size_t TextFieldComponent::SelectionEnd() const noexcept
{
    return buffer_.SelectionEnd();
}

bool TextFieldComponent::IsCaretShown() const noexcept
{
    return caretShown_;
}

void TextFieldComponent::Update(const double elapsedSeconds)
{
    clock_ += elapsedSeconds;
    Layout();
}

void TextFieldComponent::OnPointerPress(const PointerEvent& event, std::vector<Action>& actions)
{
    if (event.Button() != PointerButton::Left || !Owner().IsEnabled())
        return;
    TextEditResult result;
    // A click ends the composition as text, as in a Windows edit box.
    if (IsComposing())
    {
        result = buffer_.CommitPendingComposition();
        imeCancelPending_ = true;
        ShowText();
    }
    scrubbing_ = false;
    scrubStart_.reset();
    if (scrub_.has_value())
    {
        if (const std::optional<std::int64_t> number = ParseInteger(buffer_.Text()))
            scrubStart_ = ScrubStart{event.canvasPosition.x, *number};
    }
    const std::optional<std::size_t> index = IndexAt(event.localPosition);
    const bool doubleClick = lastPress_.has_value() && IsDoubleClick(*lastPress_, event.localPosition);
    lastPress_ = PressRecord{clock_, event.localPosition};
    if (index.has_value() && doubleClick)
    {
        const auto [begin, end] = WordAt(buffer_.Text(), *index);
        result.caretMoved = buffer_.Select(begin, end) || result.caretMoved;
        // A third press starts over.
        lastPress_.reset();
    }
    else if (index.has_value())
        result.caretMoved = buffer_.PlaceCaret(*index, false) || result.caretMoved;
    Finish(std::move(result), nullptr, actions);
}

void TextFieldComponent::OnPointerMove(const PointerEvent& event, std::vector<Action>& actions)
{
    if (!Owner().IsPressed() || IsComposing())
        return;
    if (Scrub(event, actions))
        return;
    const std::optional<std::size_t> index = IndexAt(event.localPosition);
    if (!index.has_value())
        return;
    TextEditResult result;
    result.caretMoved = buffer_.PlaceCaret(*index, true);
    if (result.caretMoved)
        Finish(std::move(result), nullptr, actions);
}

void TextFieldComponent::SetSubmitReleasesFocus(const bool releases) noexcept
{
    submitReleasesFocus_ = releases;
}

void TextFieldComponent::ReleaseFocus() noexcept
{
    if (focused_)
        releasePending_ = true;
}

void TextFieldComponent::SetScrub(const std::optional<NumberScrub> scrub) noexcept
{
    scrub_ = scrub;
}

bool TextFieldComponent::IsScrubbing() const noexcept
{
    return scrubbing_;
}

// Past the threshold the press is a drag that sets the number; true while it is.
bool TextFieldComponent::Scrub(const PointerEvent& event, std::vector<Action>& actions)
{
    if (!scrub_.has_value() || !scrubStart_.has_value())
        return false;
    const float moved = event.canvasPosition.x - scrubStart_->x;
    if (!scrubbing_ && std::abs(moved) < scrub_->threshold)
        return false;
    scrubbing_ = true;
    const auto change = static_cast<std::int64_t>(std::llround(moved * scrub_->unitsPerPixel));
    const std::int64_t value = std::clamp(scrubStart_->value + change, scrub_->minimum, scrub_->maximum);
    const std::wstring text = std::to_wstring(value);
    if (buffer_.Text() == text)
        return true;
    SetText(text);
    actions.push_back(Action{Owner().Id(), Action::ValueChanged{static_cast<double>(value)}, event.timestampTicks});
    return true;
}

void TextFieldComponent::OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions)
{
    if (event.Button() != PointerButton::Left || !scrubbing_)
        return;
    scrubbing_ = false;
    scrubStart_.reset();
    releasePending_ = true;
    const std::optional<std::int64_t> value = ParseInteger(buffer_.Text());
    actions.push_back(Action{Owner().Id(), Action::ValueCommitted{static_cast<double>(value.value_or(0))},
                             event.timestampTicks});
}

// A drag cut off another way (hidden, disabled, the router reset) puts the number back at once and reports nothing.
void TextFieldComponent::OnPressEnded() noexcept
{
    CancelScrub();
}

void TextFieldComponent::CancelScrub() noexcept
{
    const std::optional<ScrubStart> start = std::exchange(scrubStart_, std::nullopt);
    if (!std::exchange(scrubbing_, false) || !start.has_value())
        return;
    SetText(std::to_wstring(start->value));
}

bool TextFieldComponent::AcceptsKeyboardFocus() const noexcept
{
    return true;
}

bool TextFieldComponent::ComposesText() const noexcept
{
    return true;
}

void TextFieldComponent::OnKeyboardFocusGained(KeyboardContext& context, std::vector<Action>&)
{
    focused_ = true;
    releasePending_ = false;
    windowActive_ = true;
    imeArea_.reset();
    pixelScale_ = context.placement.pixelScale;
    if (context.host != nullptr)
    {
        blinkSeconds_ = context.host->CaretBlinkSeconds();
        doubleClick_ = context.host->DoubleClick();
    }
    RestartBlink();
    Parts parts = EnsureParts();
    ApplyStyle(parts);
    ShowText();
}

void TextFieldComponent::OnKeyboardFocusLost(const bool commitComposition, KeyboardContext& context,
                                             std::vector<Action>& actions)
{
    // The IME keeps its own composition while the host stays active for the next field.
    TextEditResult result = commitComposition ? CommitOwnComposition(context) : buffer_.CancelComposition();
    if (!commitComposition && context.host != nullptr)
        context.host->CancelComposition();
    focused_ = false;
    imeCancelPending_ = false;
    releasePending_ = false;
    // A drag the focus leaves (Escape) ends here: the number goes back and the release commits nothing.
    CancelScrub();
    Parts parts = EnsureParts();
    ApplyStyle(parts);
    Finish(std::move(result), context.host, actions);
}

void TextFieldComponent::OnKeyboardTurn(KeyboardContext& context, std::vector<Action>&)
{
    pixelScale_ = context.placement.pixelScale;
    if (std::exchange(releasePending_, false))
    {
        context.releaseFocus = true;
        return;
    }
    if (context.host == nullptr)
        return;
    // A click committed the composition: the IME's copy goes, and a result it already sent is late.
    if (std::exchange(imeCancelPending_, false))
    {
        context.committedComposition = true;
        context.host->CancelComposition();
    }
    const std::optional<TextInputArea> area = CaretArea(context);
    if (area.has_value() && area != imeArea_)
    {
        context.host->SetCompositionArea(*area);
        imeArea_ = area;
    }
}

void TextFieldComponent::OnTextInput(const TextInputEvent& event, KeyboardContext& context,
                                     std::vector<Action>& actions)
{
    std::visit(
        Overloaded{
            [&](const TextInputEvent::EditKey& key) { HandleEditKey(key, context, actions); },
            [&](const TextInputEvent::Character& character) {
                TextEditResult result = CommitOwnComposition(context);
                result.Merge(buffer_.InsertCharacter(character.codePoint));
                Finish(std::move(result), context.host, actions);
            },
            [&](const TextInputEvent::CompositionUpdate& update) {
                Finish(buffer_.UpdateComposition({update.text, update.cursor, update.targetBegin, update.targetEnd}),
                       context.host, actions);
            },
            [&](const TextInputEvent::CompositionCommit& commit) {
                Finish(buffer_.CommitComposition(commit.text), context.host, actions);
            },
            // An end without a result (Escape in the IME) drops what is left.
            [&](const TextInputEvent::CompositionEnd&) {
                Finish(buffer_.CancelComposition(), context.host, actions);
            },
            [&](const TextInputEvent::WindowDeactivated&) {
                windowActive_ = false;
                Finish(CommitOwnComposition(context), context.host, actions);
            },
            [&](const TextInputEvent::WindowActivated&) {
                windowActive_ = true;
                RestartBlink();
            }},
        event.kind);
}

void TextFieldComponent::HandleEditKey(const TextInputEvent::EditKey& key, KeyboardContext& context,
                                       std::vector<Action>& actions)
{
    if (key.alt)
        return;
    const std::optional<TextEditOperation> operation =
        FindTextEditOperation({key.virtualKey, key.control, key.shift});
    if (!operation.has_value())
        return;
    TextEditResult result = CommitOwnComposition(context);
    ITextInputHost* const host = context.host;
    const TextEditContext edit{MatchingStops().value_or(std::span<const CaretStop>{}),
                               [host]() -> std::optional<std::wstring> {
                                   return host != nullptr ? host->ReadClipboardText() : std::nullopt;
                               }};
    result.Merge((buffer_.*(*operation))(edit));
    if (result.canceled || (result.submitted && submitReleasesFocus_))
        context.releaseFocus = true;
    Finish(std::move(result), host, actions);
}

TextFont TextFieldComponent::FontFor(const std::wstring_view text) const
{
    return style_.text.fonts.For(text);
}

TextEditResult TextFieldComponent::CommitOwnComposition(KeyboardContext& context)
{
    if (!IsComposing())
        return {};
    context.committedComposition = true;
    if (context.host != nullptr)
        context.host->CancelComposition();
    return buffer_.CommitPendingComposition();
}

void TextFieldComponent::SnapToStops(const std::span<const CaretStop> stops)
{
    const auto snap = [stops](const std::size_t index) {
        const auto after = std::ranges::upper_bound(stops, index, {}, &CaretStop::index);
        return after == stops.begin() ? std::size_t{0} : (after - 1)->index;
    };
    const std::size_t caret = snap(buffer_.Caret());
    const std::size_t anchor = snap(buffer_.Anchor());
    if (caret != buffer_.Caret() || anchor != buffer_.Anchor())
        static_cast<void>(buffer_.Select(anchor, caret));
}

TextFieldComponent::Parts TextFieldComponent::EnsureParts()
{
    if (std::optional<Parts> found = FindParts(); found.has_value())
        return *found;
    if (parts_.has_value())
        static_cast<void>(Owner().RemoveChild(parts_->content));
    Visual2DNode& content = Owner().CreateChild("TextField.Content");
    Visual2DNode& selection = CreatePart(content, "TextField.Selection");
    TextVisualComponent& text = CreateTextPart(content, "TextField.Text");
    TextVisualComponent& placeholder = CreateTextPart(content, "TextField.Placeholder");
    Visual2DNode& compositionLine = CreatePart(content, "TextField.Composition");
    Visual2DNode& targetLine = CreatePart(content, "TextField.Target");
    Visual2DNode& caret = CreatePart(content, "TextField.Caret");
    text.SetCaretStopsRequested(true);
    parts_ = PartIds{content.Id(), selection.Id(), text.Owner().Id(), placeholder.Owner().Id(),
                     compositionLine.Id(), targetLine.Id(), caret.Id()};
    Parts parts{content, selection, text, placeholder, compositionLine, targetLine, caret};
    ApplyStyle(parts);
    placeholder.SetText(placeholder_);
    return parts;
}

std::optional<TextFieldComponent::Parts> TextFieldComponent::FindParts()
{
    if (!parts_.has_value())
        return std::nullopt;
    Visual2DNode* const content = FindChild(Owner(), parts_->content);
    if (content == nullptr)
        return std::nullopt;
    Visual2DNode* const selection = FindChild(*content, parts_->selection);
    Visual2DNode* const text = FindChild(*content, parts_->text);
    Visual2DNode* const placeholder = FindChild(*content, parts_->placeholder);
    Visual2DNode* const compositionLine = FindChild(*content, parts_->compositionLine);
    Visual2DNode* const targetLine = FindChild(*content, parts_->targetLine);
    Visual2DNode* const caret = FindChild(*content, parts_->caret);
    const std::array<Visual2DNode*, 6> nodes{selection, text, placeholder, compositionLine, targetLine, caret};
    if (std::ranges::any_of(nodes, [](const Visual2DNode* node) { return node == nullptr; }))
        return std::nullopt;
    auto* const textVisual = text->GetComponent<TextVisualComponent>();
    auto* const placeholderVisual = placeholder->GetComponent<TextVisualComponent>();
    if (textVisual == nullptr || placeholderVisual == nullptr)
        return std::nullopt;
    return Parts{*content, *selection, *textVisual, *placeholderVisual, *compositionLine, *targetLine, *caret};
}

void TextFieldComponent::ApplyStyle(Parts& parts)
{
    if (auto* frame = Owner().GetComponent<SpriteVisualComponent>())
    {
        VisualStyle look = style_.frame;
        if (focused_)
        {
            const Color focus = style_.frame.ColorFor(ControlState::Focused);
            const ImageHandle image = style_.frame.ImageFor(ControlState::Focused);
            look.normal = look.hovered = look.pressed = focus;
            look.normalImage = look.hoveredImage = look.pressedImage = image;
        }
        frame->SetStyle(look);
        frame->SetCornerRadius(style_.cornerRadius);
    }
    parts.text.SetFont(FontFor(shown_));
    parts.placeholder.SetFont(FontFor(placeholder_));
    for (TextVisualComponent* text : {&parts.text, &parts.placeholder})
    {
        text->SetFontSize(style_.text.size);
        text->SetFontWeight(style_.text.weight);
    }
    parts.text.SetTextColor(style_.text.color);
    parts.placeholder.SetTextColor(style_.placeholderColor);
    SetPartColor(parts.selection, style_.selectionColor);
    SetPartColor(parts.compositionLine, style_.compositionUnderlineColor);
    SetPartColor(parts.targetLine, style_.compositionUnderlineColor);
    SetPartColor(parts.caret, style_.caretColor);
}

void TextFieldComponent::Finish(TextEditResult result, ITextInputHost* host, std::vector<Action>& actions)
{
    if (result.clipboardWrite.has_value() && host != nullptr)
        static_cast<void>(host->WriteClipboardText(*result.clipboardWrite));
    const NodeId source = Owner().Id();
    if (result.textChanged)
        actions.push_back(Action{source, Action::TextChanged{}, 0});
    if (result.submitted)
        actions.push_back(Action{source, Action::TextSubmitted{}, 0});
    if (result.canceled)
        actions.push_back(Action{source, Action::TextCanceled{}, 0});
    if (result.textChanged || result.caretMoved)
        RestartBlink();
    ShowText();
}

void TextFieldComponent::ShowText()
{
    Parts parts = EnsureParts();
    buffer_.BuildShownText(shown_);
    parts.text.SetFont(FontFor(shown_));
    parts.text.SetText(shown_);
    parts.placeholder.Owner().SetVisible(shown_.empty() && !focused_);
    Layout();
}

void TextFieldComponent::Layout()
{
    Parts parts = EnsureParts();
    const Size size = Owner().NodeSize();
    const float padding = std::min(style_.horizontalPadding, size.width * 0.5F);
    const Size view{std::max(0.0F, size.width - padding * 2.0F), size.height};
    parts.content.SetBounds({padding, 0.0F, view.width, view.height});
    parts.content.SetClipRect({0.0F, 0.0F, view.width, view.height});
    parts.text.Owner().SetBounds({0.0F, 0.0F, view.width, view.height});
    parts.placeholder.Owner().SetBounds({0.0F, 0.0F, view.width, view.height});

    caretShown_ = false;
    std::optional<Rect> selection;
    std::optional<Rect> compositionLine;
    std::optional<Rect> targetLine;
    std::optional<Rect> caret;
    const std::optional<std::span<const CaretStop>> stops = MatchingStops();
    if (stops.has_value())
    {
        if (!IsComposing())
            SnapToStops(*stops);
        const float caretX = StopX(*stops, buffer_.ShownCaret());
        scroll_ = ScrollToShowCaret(scroll_, caretX, std::max(0.0F, view.width - style_.caretWidth),
                                    stops->back().x);
        parts.text.SetTextOffset({-scroll_, 0.0F});
        const float height = CaretHeight(parts.content);
        const float bottom = (view.height - height) * 0.5F;
        const auto band = [&](const std::size_t from, const std::size_t to, const float thickness) {
            const float left = StopX(*stops, from);
            return Rect{left - scroll_, bottom, std::max(0.0F, StopX(*stops, to) - left), thickness};
        };
        const std::optional<TextComposition>& composition = buffer_.Composition();
        if (focused_ && buffer_.HasSelection() && !composition.has_value())
            selection = band(buffer_.SelectionStart(), buffer_.SelectionEnd(), height);
        if (focused_ && composition.has_value())
        {
            const std::size_t start = buffer_.Caret();
            compositionLine = band(start, start + composition->text.size(), style_.compositionUnderlineThickness);
            if (composition->targetBegin < composition->targetEnd)
                targetLine = band(start + composition->targetBegin, start + composition->targetEnd,
                                  style_.targetUnderlineThickness);
        }
        caretShown_ = focused_ && windowActive_ && BlinkOn();
        if (caretShown_)
            caret = Rect{caretX - scroll_, bottom, style_.caretWidth, height};
    }
    PlacePart(parts.selection, selection);
    PlacePart(parts.compositionLine, compositionLine);
    PlacePart(parts.targetLine, targetLine);
    PlacePart(parts.caret, caret);
}

std::span<const CaretStop> TextFieldComponent::ShownStops()
{
    if (shown_.empty())
        return EmptyTextStops;
    return EnsureParts().text.CaretStops();
}

std::optional<std::span<const CaretStop>> TextFieldComponent::MatchingStops()
{
    const std::span<const CaretStop> stops = ShownStops();
    if (!CaretStopsMatch(stops, shown_.size()))
        return std::nullopt;
    return stops;
}

// A stop inside a cluster takes the cluster's start; the stops come in index order.
float TextFieldComponent::StopX(const std::span<const CaretStop> stops, const std::size_t index) const noexcept
{
    const auto after = std::ranges::upper_bound(stops, index, {}, &CaretStop::index);
    return after == stops.begin() ? stops.front().x : (after - 1)->x;
}

float TextFieldComponent::CaretHeight(const Visual2DNode& content) const noexcept
{
    return std::min(content.NodeSize().height, style_.text.size * CaretHeightScale);
}

std::optional<std::size_t> TextFieldComponent::IndexAt(const Point localPosition)
{
    const std::optional<std::span<const CaretStop>> stops = MatchingStops();
    if (!stops.has_value() || IsComposing())
        return std::nullopt;
    const float padding = EnsureParts().content.Bounds().x;
    return NearestCaretIndex(*stops, localPosition.x - padding + scroll_);
}

bool TextFieldComponent::IsDoubleClick(const PressRecord& first, const Point position) const noexcept
{
    const bool closeX = std::abs(position.x - first.position.x) * pixelScale_ <= static_cast<float>(doubleClick_.width);
    const bool closeY = std::abs(position.y - first.position.y) * pixelScale_ <= static_cast<float>(doubleClick_.height);
    return closeX && closeY && clock_ - first.time <= doubleClick_.seconds;
}

bool TextFieldComponent::BlinkOn() const noexcept
{
    if (!blinkSeconds_.has_value() || *blinkSeconds_ <= 0.0)
        return true;
    return std::fmod(clock_ - blinkStart_, *blinkSeconds_ * 2.0) < *blinkSeconds_;
}

void TextFieldComponent::RestartBlink() noexcept
{
    blinkStart_ = clock_;
}

std::optional<TextInputArea> TextFieldComponent::CaretArea(const KeyboardContext& context)
{
    const std::optional<std::span<const CaretStop>> stops = MatchingStops();
    if (!stops.has_value())
        return std::nullopt;
    Parts parts = EnsureParts();
    const float height = CaretHeight(parts.content);
    const float bottom = (parts.content.NodeSize().height - height) * 0.5F;
    const float x = StopX(*stops, buffer_.ShownCaret()) - scroll_;
    const Rect canvas = parts.content.MapLocalRectToCanvas({x, bottom, style_.caretWidth, height});
    const Point topLeft = context.placement.ToScreen({canvas.x, canvas.y + canvas.height});
    const Point bottomRight = context.placement.ToScreen({canvas.x + canvas.width, canvas.y});
    TextInputArea area{};
    area.x = static_cast<std::int32_t>(std::lround(topLeft.x));
    area.y = static_cast<std::int32_t>(std::lround(topLeft.y));
    area.width = static_cast<std::uint32_t>(std::max(1L, std::lround(bottomRight.x - topLeft.x)));
    area.height = static_cast<std::uint32_t>(std::max(1L, std::lround(bottomRight.y - topLeft.y)));
    return area;
}

} // namespace PhantomCore

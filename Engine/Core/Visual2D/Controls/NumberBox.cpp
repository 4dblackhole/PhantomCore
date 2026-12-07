#include "Visual2D/Controls/NumberBox.h"

#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <string>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char FrameName[] = "NumberBox.Frame", FieldName[] = "NumberBox.Field", CaptionName[] = "NumberBox.Caption",
                   UnitName[] = "NumberBox.Unit";
    constexpr std::uint16_t KeyReturn = 0x0D, KeyEscape = 0x1B, KeyUp = 0x26, KeyDown = 0x28;
    constexpr Color Clear{0.0F, 0.0F, 0.0F, 0.0F};
    // The longest text a number takes: sign, 15 significant digits, point and places, with room to spare.
    constexpr std::size_t MaximumNumberLength = 32;
    // Room for the shortest fixed-point text of any double: the smallest subnormal (4.9e-324) takes 326 characters,
    // the largest double 309.
    constexpr std::size_t FixedTextCapacity = 400;

    // Digits, '-' and '.' in every box: the commit rounds and keeps the number within the range, so a typed sign or
    // point never changes what the other digits mean, and typing and pasting take the same characters.
    TextFieldRules NumberRules()
    {
        TextFieldRules rules;
        rules.maxLength = MaximumNumberLength;
        rules.allowedCharacters = std::u32string(U"0123456789-.");
        return rules;
    }

    // Adds one to the decimal digits (no sign), carrying to the left ("9.99" is "10.00").
    void AddOneToLastDigit(std::string& digits)
    {
        for (auto place = digits.rbegin(); place != digits.rend(); ++place)
        {
            if (*place == '.')
                continue;
            if (*place != '9')
            {
                ++*place;
                return;
            }
            *place = '0';
        }
        digits.insert(digits.begin(), '1');
    }

    // Children() hands out its nodes, so a const parent still finds a node the component may change.
    [[nodiscard]] Visual2DNode* FindChild(const Visual2DNode& parent, const std::optional<NodeId> id) noexcept
    {
        for (const auto& child : parent.Children())
        {
            if (id.has_value() && child->Id() == *id)
                return child.get();
        }
        return nullptr;
    }

    int Places(const int decimals) noexcept
    {
        return std::clamp(decimals, 0, NumberBoxRange::MaximumDecimals);
    }

    void StyleLabel(Visual2DNode& label, const ControlTextStyle& style, const std::wstring& text, const bool enabled,
                    const TextAlignment alignment)
    {
        auto& component = *label.GetComponent<TextVisualComponent>();
        component.SetFont(style.fonts.For(text));
        component.SetFontSize(style.size);
        component.SetFontWeight(style.weight);
        const Color colour = style.color;
        // A disabled box dims its caption and unit like a disabled control's text.
        constexpr float DisabledAlpha = 0.45F;
        component.SetTextColor(enabled ? colour : Color{colour.red, colour.green, colour.blue, colour.alpha * DisabledAlpha});
        component.SetHorizontalAlignment(alignment);
        component.SetText(text);
    }
}

std::wstring FormatNumber(const double value, const int decimals)
{
    const int places = Places(decimals);
    std::wstring text = std::format(L"{:.{}f}", value, places);
    // A negative number that rounds to zero shows as zero.
    const bool zero = text.find_first_not_of(L"-0.") == std::wstring::npos;
    if (zero && text.starts_with(L'-'))
        text.erase(0, 1);
    return text;
}

double RoundToPlaces(const double value, const int decimals)
{
    if (!std::isfinite(value))
        return value;
    // The shortest text that reads back as value is the decimal number it stands for.
    std::array<char, FixedTextCapacity> buffer{};
    const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), std::abs(value),
                                            std::chars_format::fixed);
    if (error != std::errc{})
        return value;
    std::string digits(buffer.data(), end);
    const std::size_t point = digits.find('.');
    const std::size_t places = static_cast<std::size_t>(Places(decimals));
    if (point == std::string::npos || digits.size() - point - 1 <= places)
        return value;
    const bool up = digits[point + 1 + places] >= '5';
    digits.resize(places == 0 ? point : point + 1 + places);
    if (up)
        AddOneToLastDigit(digits);
    double rounded{};
    static_cast<void>(std::from_chars(digits.data(), digits.data() + digits.size(), rounded));
    return value < 0.0 ? -rounded : rounded;
}

std::optional<double> ParseNumber(const std::wstring_view text)
{
    if (text.empty() || text.size() > MaximumNumberLength)
        return std::nullopt;
    std::string narrow;
    narrow.reserve(text.size());
    for (const wchar_t character : text)
    {
        const bool digit = character >= L'0' && character <= L'9';
        if (!digit && character != L'-' && character != L'.')
            return std::nullopt;
        narrow.push_back(static_cast<char>(character));
    }
    double value{};
    const auto [end, error] = std::from_chars(narrow.data(), narrow.data() + narrow.size(), value);
    if (error != std::errc{} || end != narrow.data() + narrow.size())
        return std::nullopt;
    if (!std::isfinite(value))
        return std::nullopt;
    return value;
}

NumberBoxComponent::NumberBoxComponent(const NumberBoxRange range, const double value, NumberBoxStyle style)
    : range_(range), style_(std::move(style))
{
    value_ = Fit(value);
}

double NumberBoxComponent::Value() const noexcept
{
    return value_;
}

void NumberBoxComponent::SetValue(const double value)
{
    value_ = Fit(value);
    ShowValue();
}

const NumberBoxRange& NumberBoxComponent::Range() const noexcept
{
    return range_;
}

void NumberBoxComponent::SetRange(const NumberBoxRange range)
{
    range_ = range;
    value_ = Fit(value_);
    layoutPending_ = true;
    Layout();
}

const NumberBoxStyle& NumberBoxComponent::Style() const noexcept
{
    return style_;
}

void NumberBoxComponent::SetStyle(NumberBoxStyle style)
{
    style_ = std::move(style);
    layoutPending_ = true;
    Layout();
}

const std::wstring& NumberBoxComponent::Caption() const noexcept
{
    return caption_;
}

void NumberBoxComponent::SetCaption(std::wstring caption)
{
    caption_ = std::move(caption);
    layoutPending_ = true;
    Layout();
}

bool NumberBoxComponent::IsDragging() const noexcept
{
    return dragging_;
}

bool NumberBoxComponent::IsEditing() const noexcept
{
    return focused_;
}

std::wstring_view NumberBoxComponent::Text() const
{
    const TextFieldComponent* field = FindField();
    return field != nullptr ? field->Text() : std::wstring_view{};
}

void NumberBoxComponent::ReleaseFocus() noexcept
{
    if (focused_)
        releasePending_ = true;
}

double NumberBoxRange::Limit(const int decimals) noexcept
{
    constexpr double DecimalBase = 10.0;
    return std::pow(DecimalBase, MaximumDigits - Places(decimals));
}

double NumberBoxComponent::Fit(const double value) const
{
    // The ends are rounded like the value, so the value always shows as it is.
    const double limit = NumberBoxRange::Limit(range_.decimals);
    const double first = RoundToPlaces(std::clamp(range_.minimum, -limit, limit), range_.decimals);
    const double second = RoundToPlaces(std::clamp(range_.maximum, -limit, limit), range_.decimals);
    const double low = std::min(first, second), high = std::max(first, second);
    const double kept = std::isfinite(value) ? value : low;
    const double rounded = std::clamp(RoundToPlaces(std::clamp(kept, -limit, limit), range_.decimals), low, high);
    // No negative zero: it would show as "-0".
    return rounded == 0.0 ? 0.0 : rounded;
}

Rect NumberBoxComponent::BoxBounds() const noexcept
{
    const Size size = Owner().NodeSize();
    const float captionRoom = style_.captionWidth > 0.0F ? style_.captionWidth + style_.captionGap : 0.0F;
    const float left = std::min(captionRoom, size.width);
    const float room = std::max(0.0F, size.width - left);
    const float width = style_.boxWidth > 0.0F ? std::min(style_.boxWidth, room) : room;
    return {left, 0.0F, width, size.height};
}

const TextFieldComponent* NumberBoxComponent::FindField() const
{
    const Visual2DNode* node = FindChild(Owner(), field_);
    return node != nullptr ? node->GetComponent<TextFieldComponent>() : nullptr;
}

TextFieldComponent& NumberBoxComponent::Field()
{
    if (Visual2DNode* found = FindChild(Owner(), field_))
        if (auto* field = found->GetComponent<TextFieldComponent>())
            return *field;
    static_cast<void>(Frame());
    Visual2DNode& node = CreatePanel(Owner(), BoxBounds(), FieldName);
    auto& field = node.AddComponent<TextFieldComponent>(FieldStyle(), NumberRules());
    field_ = node.Id();
    field.SetText(FormatNumber(value_, range_.decimals));
    return field;
}

TextFieldStyle NumberBoxComponent::FieldStyle() const
{
    TextFieldStyle field = style_.field;
    field.frame = StateColors::Solid(Clear);
    return field;
}

Visual2DNode& NumberBoxComponent::Frame()
{
    if (Visual2DNode* found = FindChild(Owner(), frame_))
        return *found;
    // Made before the field, so the field draws over it.
    Visual2DNode& made = CreatePanel(Owner(), BoxBounds(), FrameName);
    frame_ = made.Id();
    paintedFrame_.reset();
    return made;
}

void NumberBoxComponent::PaintFrame()
{
    const ControlState state = ControlStateOf(Owner(), focused_);
    if (paintedFrame_ == state)
        return;
    Visual2DNode& frame = Frame();
    PaintFill(frame, style_.frame, state);
    if (auto* sprite = frame.GetComponent<SpriteVisualComponent>())
        sprite->SetCornerRadius(style_.frame.cornerRadius);
    paintedFrame_ = state;
}

Visual2DNode& NumberBoxComponent::Label(std::optional<NodeId>& id, const char* const name)
{
    if (Visual2DNode* found = FindChild(Owner(), id))
        return *found;
    Visual2DNode& made = CreateLabel(Owner(), {}, L"", name);
    id = made.Id();
    return made;
}

void NumberBoxComponent::Layout()
{
    Visual2DNode& owner = Owner();
    const Size size = owner.NodeSize();
    const bool enabled = owner.IsEnabled();
    if (auto* sprite = owner.GetComponent<SpriteVisualComponent>())
        sprite->SetStyle(StateColors::Solid(Clear));
    const Rect box = BoxBounds();
    TextFieldComponent& field = Field();
    field.SetStyle(FieldStyle());
    field.SetRules(NumberRules());
    if (Visual2DNode* fieldNode = FindChild(owner, field_))
        fieldNode->SetBounds(box);
    Frame().SetBounds(box);
    paintedFrame_.reset();
    PaintFrame();
    if (style_.captionWidth > 0.0F || captionNode_.has_value())
    {
        Visual2DNode& caption = Label(captionNode_, CaptionName);
        caption.SetBounds({0.0F, 0.0F, std::min(style_.captionWidth, size.width), size.height});
        StyleLabel(caption, style_.caption, caption_, enabled, TextAlignment::Leading);
    }
    if (!style_.unit.empty() || unitNode_.has_value())
    {
        Visual2DNode& unit = Label(unitNode_, UnitName);
        const float left = box.x + box.width + style_.unitGap;
        unit.SetBounds({left, 0.0F, std::max(0.0F, size.width - left), size.height});
        StyleLabel(unit, style_.unitText, style_.unit, enabled, TextAlignment::Leading);
    }
    if (!focused_)
        ShowValue();
    laidOut_ = size;
    layoutPending_ = false;
}

void NumberBoxComponent::ShowValue()
{
    Field().SetText(FormatNumber(value_, range_.decimals));
}

bool NumberBoxComponent::TakeText(std::vector<Action>& actions, const std::int64_t timestampTicks)
{
    const std::optional<double> typed = ParseNumber(Field().Text());
    const double next = typed.has_value() ? Fit(*typed) : value_;
    const bool changed = next != value_;
    value_ = next;
    ShowValue();
    if (changed)
        actions.push_back(Action{Owner().Id(), Action::ValueCommitted{value_}, timestampTicks});
    return changed;
}

void NumberBoxComponent::Step(const int ticks, std::vector<Action>& actions, const std::int64_t timestampTicks)
{
    if (ticks == 0)
        return;
    const std::optional<double> typed = ParseNumber(Field().Text());
    const double from = typed.has_value() ? Fit(*typed) : value_;
    const double next = Fit(from + static_cast<double>(ticks) * range_.step);
    const bool changed = next != value_;
    value_ = next;
    ShowValue();
    if (changed)
        actions.push_back(Action{Owner().Id(), Action::ValueCommitted{value_}, timestampTicks});
}

bool NumberBoxComponent::CancelDrag() noexcept
{
    const std::optional<Press> press = std::exchange(press_, std::nullopt);
    if (!std::exchange(dragging_, false) || !press.has_value())
        return false;
    value_ = press->value;
    // Shown at once, so a screen that reads right after sees them put back: a number being typed stays typed.
    if (Visual2DNode* fieldNode = FindChild(Owner(), field_))
        if (auto* field = fieldNode->GetComponent<TextFieldComponent>())
            field->SetText(press->text);
    return true;
}

void NumberBoxComponent::Update(double)
{
    const Size size = Owner().NodeSize();
    const bool resized = size.width != laidOut_.width || size.height != laidOut_.height;
    if (resized || layoutPending_)
        Layout();
    PaintFrame();
}

bool NumberBoxComponent::HitTest(const Point localPosition) const noexcept
{
    const Rect box = BoxBounds();
    const bool insideX = localPosition.x >= box.x && localPosition.x <= box.x + box.width;
    const bool insideY = localPosition.y >= box.y && localPosition.y <= box.y + box.height;
    return insideX && insideY;
}

void NumberBoxComponent::OnPointerPress(const PointerEvent& event, std::vector<Action>&)
{
    if (event.Button() != PointerButton::Left || !Owner().IsEnabled())
        return;
    const std::wstring text(Field().Text());
    const std::optional<double> typed = ParseNumber(text);
    press_ = Press{event.canvasPosition.x, value_, text, typed.has_value() ? Fit(*typed) : value_};
    dragging_ = false;
    // A click places the caret (and a double click selects) as in a text field, in the box's own coordinates.
    PointerEvent inField = event;
    const Rect box = BoxBounds();
    inField.localPosition = {event.localPosition.x - box.x, event.localPosition.y - box.y};
    std::vector<Action> inside;
    Field().OnPointerPress(inField, inside);
}

void NumberBoxComponent::OnPointerMove(const PointerEvent& event, std::vector<Action>& actions)
{
    if (!press_.has_value())
        return;
    const float moved = event.canvasPosition.x - press_->x;
    if (!dragging_ && std::abs(moved) < style_.dragThreshold)
        return;
    dragging_ = true;
    const float pixelsPerStep = std::max(style_.pixelsPerStep, 1.0F);
    const auto ticks = static_cast<double>(std::lround(moved / pixelsPerStep));
    const double next = Fit(press_->from + ticks * range_.step);
    if (next == value_ && Field().Text() == FormatNumber(value_, range_.decimals))
        return;
    value_ = next;
    ShowValue();
    actions.push_back(Action{Owner().Id(), Action::ValueChanged{value_}, event.timestampTicks});
}

void NumberBoxComponent::OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions)
{
    if (event.Button() != PointerButton::Left || !press_.has_value())
        return;
    press_.reset();
    if (!std::exchange(dragging_, false))
        return;
    // A drag sets the value: the box gives the keyboard up, as a drag is no typing.
    releasePending_ = true;
    actions.push_back(Action{Owner().Id(), Action::ValueCommitted{value_}, event.timestampTicks});
}

void NumberBoxComponent::OnPointerWheel(const PointerEvent& event, std::vector<Action>& actions)
{
    if (!focused_ || !Owner().IsEnabled() || dragging_)
        return;
    wheelRemainder_ += event.WheelDelta().value_or(0.0F);
    const float notches = std::trunc(wheelRemainder_);
    wheelRemainder_ -= notches;
    Step(static_cast<int>(notches), actions, event.timestampTicks);
}

void NumberBoxComponent::OnPressEnded() noexcept
{
    CancelDrag();
}

bool NumberBoxComponent::UsesWheel() const noexcept
{
    return focused_ && Owner().IsEnabled();
}

bool NumberBoxComponent::AcceptsKeyboardFocus() const noexcept
{
    return Owner().IsEnabled();
}

bool NumberBoxComponent::ComposesText() const noexcept
{
    return true;
}

void NumberBoxComponent::OnKeyboardFocusGained(KeyboardContext& context, std::vector<Action>&)
{
    focused_ = true;
    releasePending_ = false;
    wheelRemainder_ = 0.0F;
    std::vector<Action> inside;
    Field().OnKeyboardFocusGained(context, inside);
}

void NumberBoxComponent::OnKeyboardFocusLost(const bool commitComposition, KeyboardContext& context,
                                             std::vector<Action>& actions)
{
    std::vector<Action> inside;
    Field().OnKeyboardFocusLost(commitComposition, context, inside);
    focused_ = false;
    releasePending_ = false;
    // A drag the focus leaves ends here as cancelled; the text typed before it (or the shown value) is taken.
    CancelDrag();
    static_cast<void>(TakeText(actions, 0));
}

void NumberBoxComponent::OnKeyboardTurn(KeyboardContext& context, std::vector<Action>&)
{
    if (std::exchange(releasePending_, false))
    {
        context.releaseFocus = true;
        return;
    }
    std::vector<Action> inside;
    Field().OnKeyboardTurn(context, inside);
}

void NumberBoxComponent::OnTextInput(const TextInputEvent& event, KeyboardContext& context, std::vector<Action>& actions)
{
    const auto* key = std::get_if<TextInputEvent::EditKey>(&event.kind);
    const bool plain = key != nullptr && !key->alt && !key->control;
    if (plain && key->virtualKey == KeyEscape)
    {
        // Escape drops the typed text (a drag's too) and gives the keyboard up; nothing is reported.
        CancelDrag();
        ShowValue();
        context.releaseFocus = true;
        return;
    }
    if (plain && key->virtualKey == KeyReturn)
    {
        // In a drag, Enter cancels it and takes the text typed before it.
        CancelDrag();
        static_cast<void>(TakeText(actions, 0));
        context.releaseFocus = true;
        return;
    }
    const bool up = plain && key->virtualKey == KeyUp, down = plain && key->virtualKey == KeyDown;
    if (up || down)
    {
        if (!dragging_ && Owner().IsEnabled())
            Step(up ? 1 : -1, actions, 0);
        return;
    }
    // The rest edits the text as in a text field; the field's own actions stay inside (the box reports values).
    std::vector<Action> inside;
    Field().OnTextInput(event, context, inside);
}

Visual2DNode& CreateNumberBox(Visual2DNode& parent, const Rect bounds, const NumberBoxRange range, const double value,
                              NumberBoxStyle style, std::string name)
{
    Visual2DNode& node = CreatePanel(parent, bounds, std::move(name));
    // The component's own hit test is the box (no collider: the caption and the unit take no press).
    node.AddComponent<NumberBoxComponent>(range, value, std::move(style)).Update(0.0);
    return node;
}

} // namespace PhantomCore

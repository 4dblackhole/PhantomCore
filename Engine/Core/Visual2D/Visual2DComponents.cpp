#include "Visual2D/Visual2DComponents.h"

#include <algorithm>
#include <cmath>


namespace PhantomCore
{
namespace
{
    [[nodiscard]] DrawPacket MakeRectangle(
        const Rect bounds,
        const Color color,
        const float cornerRadius = 0.0F)
    {
        DrawPacket packet{};
        packet.bounds = bounds;
        packet.color = color;
        packet.content = RectanglePacket{cornerRadius};
        return packet;
    }

    [[nodiscard]] DrawPacket MakeText(const Rect bounds, const Color color, TextContentHandle text,
                                      const Point offset = {}, TextMeasurementHandle measurement = nullptr)
    {
        DrawPacket packet{};
        packet.bounds = bounds;
        packet.color = color;
        packet.content = TextPacket{std::move(text), offset, std::move(measurement)};
        return packet;
    }

    // A finite position and a finite, non-negative size.
    [[nodiscard]] bool IsFiniteNonNegative(const Rect rect) noexcept
    {
        if (!std::isfinite(rect.x) || !std::isfinite(rect.y))
            return false;
        if (!std::isfinite(rect.width) || !std::isfinite(rect.height))
            return false;
        return rect.width >= 0.0F && rect.height >= 0.0F;
    }

    [[nodiscard]] Rect NodeRect(const Visual2DNode& node) noexcept
    {
        const Size size = node.NodeSize();
        return {0.0F, 0.0F, size.width, size.height};
    }

    void ValidatePositive(const float value, const char* message)
    {
        if (!std::isfinite(value) || value <= 0.0F)
        {
            throw std::invalid_argument(message);
        }
    }

    // A system or file font names its family or path; a memory font carries its bytes.
    void ValidateFont(const TextFont& font)
    {
        if (font.source == TextFontSource::Memory)
        {
            if (font.bytes.empty())
                throw std::invalid_argument("Visual2D memory fonts require their bytes.");
            return;
        }
        if (font.source != TextFontSource::Default && font.value.empty())
        {
            throw std::invalid_argument(
                "Visual2D system and file fonts require a name or path.");
        }
    }
}

const VisualStyle& SpriteVisualComponent::Style() const noexcept
{
    return style_;
}

void SpriteVisualComponent::SetStyle(const VisualStyle& style) noexcept
{
    style_ = style;
}

void SpriteVisualComponent::SetImage(const ImageHandle image) noexcept
{
    style_.normalImage = image;
    style_.hoveredImage = image;
    style_.pressedImage = image;
    style_.disabledImage = image;
}

void SpriteVisualComponent::SetTint(const Color tint) noexcept
{
    style_.normal = tint;
    style_.hovered = tint;
    style_.pressed = tint;
    style_.disabled = tint;
}

float SpriteVisualComponent::CornerRadius() const noexcept
{
    return cornerRadius_;
}

void SpriteVisualComponent::SetCornerRadius(const float radius)
{
    if (!std::isfinite(radius) || radius < 0.0F)
    {
        throw std::invalid_argument(
            "A Sprite corner radius must be finite and non-negative.");
    }
    cornerRadius_ = radius;
}

Float2 SpriteVisualComponent::UvScale() const noexcept
{
    return uvScale_;
}

Float2 SpriteVisualComponent::UvOffset() const noexcept
{
    return uvOffset_;
}

void SpriteVisualComponent::SetUvTransform(
    const Float2 scale,
    const Float2 offset) noexcept
{
    uvScale_ = scale;
    uvOffset_ = offset;
}

const ImageSlices& SpriteVisualComponent::Slices() const noexcept
{
    return slices_;
}

void SpriteVisualComponent::SetSlices(const ImageSlices slices) noexcept
{
    slices_ = slices;
}

// The ends keep the image's proportions at the drawn height; on a node narrower than both ends together, both shrink
// by the same ratio and the middle is left out. Ends that would cover the image are fitted first (ImageSlices::Fitted).
void SpriteVisualComponent::AppendSlices(std::vector<DrawPacket>& packets, const Rect bounds, const ImageHandle image,
                                         const Color color) const
{
    const ImageSlices fitted = slices_.Fitted();
    const float scale = bounds.height / fitted.source.height;
    float left = fitted.left * scale;
    float right = fitted.right * scale;
    if (const float ends = left + right; ends > bounds.width)
    {
        left *= bounds.width / ends;
        right *= bounds.width / ends;
    }
    const float leftShare = fitted.left / fitted.source.width;
    const float rightShare = fitted.right / fitted.source.width;
    const float middle = bounds.width - left - right;
    const auto slice = [&](const float x, const float width, const float u, const float uWidth) {
        if (width <= 0.0F || uWidth <= 0.0F)
            return;
        DrawPacket packet{};
        packet.bounds = {bounds.x + x, bounds.y, width, bounds.height};
        packet.color = color;
        packet.content = ImagePacket{image, {uWidth, 1.0F}, {u, 0.0F}, 0.0F};
        packets.push_back(std::move(packet));
    };
    slice(0.0F, left, 0.0F, leftShare);
    slice(left, middle, leftShare, 1.0F - leftShare - rightShare);
    slice(left + middle, right, 1.0F - rightShare, rightShare);
}

void SpriteVisualComponent::AppendDrawPackets(
    std::vector<DrawPacket>& packets) const
{
    const Rect bounds = NodeRect(Owner());
    if (bounds.width <= 0.0F || bounds.height <= 0.0F)
    {
        return;
    }
    const Color color = CurrentColor();
    const ImageHandle image = CurrentImage();
    if (image && slices_.Sliced())
    {
        AppendSlices(packets, bounds, image, color);
        return;
    }
    if (image)
    {
        DrawPacket packet{};
        packet.bounds = bounds;
        packet.color = color;
        packet.content = ImagePacket{image, uvScale_, uvOffset_, cornerRadius_};
        packets.push_back(std::move(packet));
    }
    else if (color.alpha > 0.0F)
    {
        packets.push_back(MakeRectangle(bounds, color, cornerRadius_));
    }
}

Color SpriteVisualComponent::CurrentColor() const noexcept
{
    if (!Owner().IsEnabled())
    {
        return style_.disabled;
    }
    if (Owner().IsPressed())
    {
        return style_.pressed;
    }
    return Owner().IsHovered() ? style_.hovered : style_.normal;
}

ImageHandle SpriteVisualComponent::CurrentImage() const noexcept
{
    if (!Owner().IsEnabled())
    {
        return style_.disabledImage;
    }
    if (Owner().IsPressed())
    {
        return style_.pressedImage;
    }
    return Owner().IsHovered() ? style_.hoveredImage : style_.normalImage;
}

TextVisualComponent::TextVisualComponent(std::wstring text)
    : text_(std::move(text))
{
    RenewContent();
}

void TextVisualComponent::RenewContent()
{
    content_.reset();
    measurement_.reset();
    if (text_.empty())
        return;
    content_ = std::make_shared<const TextContent>(TextContent{text_, font_, fontSize_, alignment_, fontWeight_});
    measurement_ = std::make_shared<TextMeasurement>();
    measurement_->caretStopsRequested = caretStopsRequested_;
}

std::wstring_view TextVisualComponent::Text() const noexcept
{
    return text_;
}

void TextVisualComponent::SetText(std::wstring text)
{
    if (text_ == text)
        return;
    text_ = std::move(text);
    RenewContent();
}

const TextFont& TextVisualComponent::Font() const noexcept
{
    return font_;
}

void TextVisualComponent::SetFont(TextFont font)
{
    ValidateFont(font);
    if (font_ == font)
        return;
    font_ = std::move(font);
    RenewContent();
}

float TextVisualComponent::FontSize() const noexcept
{
    return fontSize_;
}

void TextVisualComponent::SetFontSize(const float fontSize)
{
    ValidatePositive(fontSize, "Visual2D font size must be positive.");
    if (fontSize_ == fontSize)
        return;
    fontSize_ = fontSize;
    RenewContent();
}

Color TextVisualComponent::TextColor() const noexcept
{
    return textColor_;
}

std::uint16_t TextVisualComponent::FontWeight() const noexcept
{
    return fontWeight_;
}

void TextVisualComponent::SetFontWeight(const std::uint16_t weight)
{
    if (weight < 1 || weight > 999)
        throw std::invalid_argument("Visual2D font weight must be in 1..999.");
    if (fontWeight_ == weight)
        return;
    fontWeight_ = weight;
    RenewContent();
}

void TextVisualComponent::SetTextColor(const Color color) noexcept
{
    textColor_ = color;
}

TextAlignment TextVisualComponent::HorizontalAlignment() const noexcept
{
    return alignment_;
}

void TextVisualComponent::SetHorizontalAlignment(
    const TextAlignment alignment)
{
    if (alignment_ == alignment)
        return;
    alignment_ = alignment;
    RenewContent();
}

Rect TextVisualComponent::ContentBounds() const noexcept
{
    return contentBounds_.value_or(NodeRect(Owner()));
}

void TextVisualComponent::SetContentBounds(const Rect bounds)
{
    if (!IsFiniteNonNegative(bounds))
    {
        throw std::invalid_argument(
            "Visual2D text bounds must be finite and non-negative.");
    }
    contentBounds_ = bounds;
}

void TextVisualComponent::AppendDrawPackets(
    std::vector<DrawPacket>& packets) const
{
    if (content_)
    {
        const Rect bounds = ContentBounds();
        const Color color{textColor_.red, textColor_.green, textColor_.blue,
                          Owner().IsEnabled() ? textColor_.alpha : textColor_.alpha * 0.55F};
        packets.push_back(MakeText(bounds, color, content_, textOffset_, measurement_));
        if (repeatOffset_)
        {
            packets.push_back(MakeText(bounds, color, content_,
                                       {textOffset_.x + repeatOffset_->x, textOffset_.y + repeatOffset_->y}, measurement_));
        }
    }
}

std::optional<Size> TextVisualComponent::MeasuredSize() const noexcept
{
    return measurement_ ? measurement_->size : std::nullopt;
}

void TextVisualComponent::SetCaretStopsRequested(const bool requested)
{
    if (caretStopsRequested_ == requested)
        return;
    caretStopsRequested_ = requested;
    RenewContent();
}

std::span<const CaretStop> TextVisualComponent::CaretStops() const noexcept
{
    return measurement_ ? std::span<const CaretStop>{measurement_->caretStops} : std::span<const CaretStop>{};
}

void TextVisualComponent::SetTextOffset(Point offset)
{
    if (!std::isfinite(offset.x) || !std::isfinite(offset.y))
        throw std::invalid_argument("Visual2D text offset must be finite.");
    textOffset_ = offset;
}

void TextVisualComponent::SetRepeatOffset(std::optional<Point> offset)
{
    if (offset && (!std::isfinite(offset->x) || !std::isfinite(offset->y)))
        throw std::invalid_argument("Visual2D repeat offset must be finite.");
    repeatOffset_ = offset;
}

RectangleCollider2DComponent::RectangleCollider2DComponent(
    const Rect localBounds)
{
    SetLocalBounds(localBounds);
}

void RectangleCollider2DComponent::SetLocalBounds(const Rect localBounds)
{
    if (!IsFiniteNonNegative(localBounds))
    {
        throw std::invalid_argument(
            "A Visual2D collider requires finite non-negative bounds.");
    }
    localBounds_ = localBounds;
}

void RectangleCollider2DComponent::UseNodeBounds() noexcept
{
    localBounds_.reset();
}

bool RectangleCollider2DComponent::HitTest(
    const Point localPosition) const noexcept
{
    return localBounds_.value_or(NodeRect(Owner())).Contains(localPosition);
}

CircleCollider2DComponent::CircleCollider2DComponent(
    const Point center,
    const float radius)
{
    SetCircle(center, radius);
}

Point CircleCollider2DComponent::Center() const noexcept
{
    return center_;
}

float CircleCollider2DComponent::Radius() const noexcept
{
    return radius_;
}

void CircleCollider2DComponent::SetCircle(
    const Point center,
    const float radius)
{
    const bool finiteCenter = std::isfinite(center.x) && std::isfinite(center.y);
    const bool validRadius = std::isfinite(radius) && radius >= 0.0F;
    if (!finiteCenter || !validRadius)
    {
        throw std::invalid_argument(
            "A Visual2D circle collider requires finite values.");
    }
    center_ = center;
    radius_ = radius;
}

bool CircleCollider2DComponent::HitTest(
    const Point localPosition) const noexcept
{
    const float x = localPosition.x - center_.x;
    const float y = localPosition.y - center_.y;
    return x * x + y * y <= radius_ * radius_;
}

CustomCollider2DComponent::CustomCollider2DComponent(
    HitTestHandler handler)
    : handler_(std::move(handler))
{
    if (!handler_)
    {
        throw std::invalid_argument(
            "A custom Visual2D collider requires a hit-test strategy.");
    }
}

void CustomCollider2DComponent::SetHandler(HitTestHandler handler)
{
    if (!handler)
    {
        throw std::invalid_argument(
            "A custom Visual2D collider requires a hit-test strategy.");
    }
    handler_ = std::move(handler);
}

bool CustomCollider2DComponent::HitTest(
    const Point localPosition) const
{
    return handler_ && handler_(Owner(), localPosition);
}

PointerReceiverComponent::PointerReceiverComponent(PointerHandler handler, PointerHandler wheelHandler)
    : handler_(std::move(handler)), wheelHandler_(std::move(wheelHandler))
{
}

void PointerReceiverComponent::SetHandler(PointerHandler handler)
{
    handler_ = std::move(handler);
}

void PointerReceiverComponent::SetWheelHandler(PointerHandler wheelHandler)
{
    wheelHandler_ = std::move(wheelHandler);
}

bool PointerReceiverComponent::UsesWheel() const noexcept
{
    return static_cast<bool>(wheelHandler_);
}

void PointerReceiverComponent::OnPointerEnter(const PointerEvent& event, std::vector<Action>& actions)
{
    Forward(event, actions);
}

void PointerReceiverComponent::OnPointerLeave(const PointerEvent& event, std::vector<Action>& actions)
{
    Forward(event, actions);
}

void PointerReceiverComponent::OnPointerMove(const PointerEvent& event, std::vector<Action>& actions)
{
    Forward(event, actions);
}

void PointerReceiverComponent::OnPointerWheel(const PointerEvent& event, std::vector<Action>& actions)
{
    if (wheelHandler_)
        wheelHandler_(Owner(), event, actions);
    else
        Forward(event, actions);
}

void PointerReceiverComponent::OnPointerPress(const PointerEvent& event, std::vector<Action>& actions)
{
    Forward(event, actions);
}

void PointerReceiverComponent::OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions)
{
    Forward(event, actions);
}

void PointerReceiverComponent::OnPointerClick(const PointerEvent& event, std::vector<Action>& actions)
{
    Forward(event, actions);
}

void PointerReceiverComponent::Forward(const PointerEvent& event, std::vector<Action>& actions)
{
    if (handler_)
    {
        handler_(Owner(), event, actions);
    }
}

AnimatorComponent::AnimatorComponent(AnimationHandler handler)
    : handler_(std::move(handler))
{
}

void AnimatorComponent::SetHandler(AnimationHandler handler)
{
    handler_ = std::move(handler);
}

void AnimatorComponent::Update(const double elapsedSeconds)
{
    if (handler_)
    {
        handler_(Owner(), elapsedSeconds);
    }
}

void ButtonBehaviorComponent::OnPointerClick(const PointerEvent& event, std::vector<Action>& actions)
{
    actions.push_back(Action{Owner().Id(), Action::Clicked{}, event.timestampTicks});
}

ToggleBehaviorComponent::ToggleBehaviorComponent(const bool checked)
    : checked_(checked)
{
}

bool ToggleBehaviorComponent::IsChecked() const noexcept
{
    return checked_;
}

void ToggleBehaviorComponent::SetChecked(const bool checked) noexcept
{
    checked_ = checked;
}

void ToggleBehaviorComponent::AppendDrawPackets(
    std::vector<DrawPacket>& packets) const
{
    const Size size = Owner().NodeSize();
    const float indicatorSize = std::min(size.height * 0.5F, 18.0F);
    packets.push_back(MakeRectangle(
        {10.0F,
            (size.height - indicatorSize) * 0.5F,
            indicatorSize,
            indicatorSize},
        checked_
            ? Color{0.20F, 0.85F, 0.48F, 1.0F}
            : Color{0.08F, 0.09F, 0.12F, 1.0F}));
}

void ToggleBehaviorComponent::OnPointerClick(const PointerEvent& event, std::vector<Action>& actions)
{
    checked_ = !checked_;
    actions.push_back(Action{Owner().Id(), Action::ValueChanged{checked_ ? 1.0F : 0.0F}, event.timestampTicks});
}

SliderBehaviorComponent::SliderBehaviorComponent(const float value)
{
    SetValue(value);
}

float SliderBehaviorComponent::Value() const noexcept
{
    return value_;
}

void SliderBehaviorComponent::SetValue(const float value) noexcept
{
    value_ = std::clamp(value, 0.0F, 1.0F);
}

void SliderBehaviorComponent::AppendDrawPackets(
    std::vector<DrawPacket>& packets) const
{
    const Size size = Owner().NodeSize();
    const float trackHeight = std::min(6.0F, size.height);
    const Rect track{
        8.0F,
        (size.height - trackHeight) * 0.5F,
        std::max(0.0F, size.width - 16.0F),
        trackHeight};
    packets.push_back(MakeRectangle(
        track,
        {0.08F, 0.09F, 0.12F, 1.0F}));
    constexpr float thumbWidth = 12.0F;
    packets.push_back(MakeRectangle(
        {track.x + track.width * value_ - thumbWidth * 0.5F,
            5.0F,
            thumbWidth,
            std::max(0.0F, size.height - 10.0F)},
        {0.30F, 0.70F, 1.0F, 1.0F}));
}

void SliderBehaviorComponent::OnPointerPress(const PointerEvent& event, std::vector<Action>& actions)
{
    UpdateFromPointer(event, actions);
}

// The router sends moves to the captured slider; a move without a press does not drag.
void SliderBehaviorComponent::OnPointerMove(const PointerEvent& event, std::vector<Action>& actions)
{
    if (Owner().IsPressed())
    {
        UpdateFromPointer(event, actions);
    }
}

void SliderBehaviorComponent::UpdateFromPointer(
    const PointerEvent& event,
    std::vector<Action>& actions)
{
    const float usableWidth = std::max(Owner().NodeSize().width - 16.0F, 1.0F);
    const float updated = std::clamp(
        (event.localPosition.x - 8.0F) / usableWidth,
        0.0F,
        1.0F);
    if (updated == value_)
    {
        return;
    }
    value_ = updated;
    actions.push_back(Action{Owner().Id(), Action::ValueChanged{value_}, event.timestampTicks});
}

} // namespace PhantomCore

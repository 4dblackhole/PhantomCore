#pragma once

// The basic Visual2D components (a slider is Controls/Slider.h).

#include "Visual2D/Visual2DNode.h"

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string_view>


namespace PhantomCore
{
class SpriteVisualComponent final : public Visual2DComponent
{
public:
    [[nodiscard]] const VisualStyle& Style() const noexcept;
    void SetStyle(const VisualStyle& style) noexcept;
    void SetImage(ImageHandle image) noexcept;
    void SetTint(Color tint) noexcept;
    [[nodiscard]] const std::optional<ImageDuotone>& Duotone() const noexcept;
    // Draws the image in two colours by its dark and light instead of its own colours (ImageDuotone); the tint
    // multiplies the result as before. Equal colours draw the image's shape in one colour. A colour fill without an
    // image is not changed, and nullopt draws the image's own colours again.
    void SetDuotone(std::optional<ImageDuotone> duotone) noexcept;
    [[nodiscard]] float CornerRadius() const noexcept;
    // Radius is measured in the node's local Canvas units. It applies to
    // both solid fills and images without changing layout or batching.
    void SetCornerRadius(float radius);
    [[nodiscard]] Float2 UvScale() const noexcept;
    [[nodiscard]] Float2 UvOffset() const noexcept;
    void SetUvTransform(
        Float2 scale,
        Float2 offset) noexcept;
    [[nodiscard]] const ImageSlices& Slices() const noexcept;
    // A sliced image is drawn as three image packets (left end, middle, right end) over the whole image, without the
    // UV transform and the corner radius; a colour fill is not sliced.
    void SetSlices(ImageSlices slices) noexcept;

    void AppendDrawPackets(
        std::vector<DrawPacket>& packets) const override;

private:
    [[nodiscard]] Color CurrentColor() const noexcept;
    [[nodiscard]] ImageHandle CurrentImage() const noexcept;
    void AppendSlices(std::vector<DrawPacket>& packets, Rect bounds, ImageHandle image, Color color) const;

    VisualStyle style_{};
    Float2 uvScale_{1.0F, 1.0F};
    Float2 uvOffset_{};
    float cornerRadius_{};
    ImageSlices slices_{};
    std::optional<ImageDuotone> duotone_{};
};

class TextVisualComponent final : public Visual2DComponent
{
public:
    explicit TextVisualComponent(std::wstring text = {});

    [[nodiscard]] std::wstring_view Text() const noexcept;
    void SetText(std::wstring text);
    [[nodiscard]] const TextFont& Font() const noexcept;
    void SetFont(TextFont font);
    [[nodiscard]] float FontSize() const noexcept;
    void SetFontSize(float fontSize);
    [[nodiscard]] std::uint16_t FontWeight() const noexcept;
    // OpenType weight, 1..999; changing it invalidates shaping/measurement.
    void SetFontWeight(std::uint16_t weight);
    [[nodiscard]] Color TextColor() const noexcept;
    void SetTextColor(Color color) noexcept;
    [[nodiscard]] TextAlignment HorizontalAlignment() const noexcept;
    void SetHorizontalAlignment(TextAlignment alignment) noexcept;
    [[nodiscard]] Rect ContentBounds() const noexcept;
    void SetContentBounds(Rect bounds);
    // How many times the text content was made: setters only empty it and a draw makes it once.
    [[nodiscard]] std::size_t ContentBuilds() const noexcept
    {
        return contentBuilds_;
    }
    [[nodiscard]] std::optional<Size> MeasuredSize() const noexcept;
    // Asks the renderer to publish caret stops with the size; a text field's label does. Off by default, so
    // other labels cost nothing.
    void SetCaretStopsRequested(bool requested);
    // The stops the renderer measured for the current text; empty until it drew it (see TextMeasurement).
    [[nodiscard]] std::span<const CaretStop> CaretStops() const noexcept;
    // Moves glyphs inside the unchanged layout/clip rectangle.
    void SetTextOffset(Point offset);
    // Optional second copy shares the same shaping result; its displacement
    // is relative to the first copy. Animation remains a Client responsibility.
    void SetRepeatOffset(std::optional<Point> offset);

    void AppendDrawPackets(
        std::vector<DrawPacket>& packets) const override;

private:
    // Empties what was made; the next draw makes it again.
    void DropContent() noexcept;
    // Makes content_ and measurement_ when they are empty and there is text.
    void MakeContent() const;

    std::wstring text_;
    TextFont font_;
    float fontSize_{18.0F};
    std::uint16_t fontWeight_{400};
    Color textColor_{1.0F, 1.0F, 1.0F, 1.0F};
    TextAlignment alignment_{TextAlignment::Leading};
    bool caretStopsRequested_{};
    std::optional<Rect> contentBounds_;
    Point textOffset_{};
    std::optional<Point> repeatOffset_;
    // Made when drawn after a change of text, font, size, weight, alignment or caret stops request (the setters only
    // empty them); null before that and while there is no text.
    // style-allow(mutable): lazy, made by the const AppendDrawPackets after a setter emptied it.
    mutable TextContentHandle content_;
    // style-allow(mutable): lazy, made with content_.
    mutable TextMeasurementHandle measurement_;
    // style-allow(mutable): counter, how many times content_ was made.
    mutable std::size_t contentBuilds_{};
};

class RectangleCollider2DComponent final : public Visual2DComponent
{
public:
    RectangleCollider2DComponent() = default;
    explicit RectangleCollider2DComponent(Rect localBounds);

    void SetLocalBounds(Rect localBounds);
    void UseNodeBounds() noexcept;
    [[nodiscard]] bool HitTest(Point localPosition) const noexcept override;

private:
    std::optional<Rect> localBounds_;
};

class CircleCollider2DComponent final : public Visual2DComponent
{
public:
    CircleCollider2DComponent(Point center, float radius);
    [[nodiscard]] Point Center() const noexcept;
    [[nodiscard]] float Radius() const noexcept;
    void SetCircle(Point center, float radius);
    [[nodiscard]] bool HitTest(Point localPosition) const noexcept override;

private:
    Point center_{};
    float radius_{};
};

using HitTestHandler = std::function<bool(
    const Visual2DNode&,
    Point)>;

// Strategy component for triangles, masks or game-specific collision.
class CustomCollider2DComponent final : public Visual2DComponent
{
public:
    explicit CustomCollider2DComponent(HitTestHandler handler);
    void SetHandler(HitTestHandler handler);
    [[nodiscard]] bool HitTest(Point localPosition) const override;

private:
    HitTestHandler handler_;
};

using PointerHandler = std::function<void(
    Visual2DNode&,
    const PointerEvent&,
    std::vector<Action>&)>;

class PointerReceiverComponent final : public Visual2DComponent
{
public:
    // wheelHandler: given, it takes the wheel turns (instead of handler) and the receiver uses the wheel, so the
    // turn stops here (Visual2DComponent::UsesWheel); without it the turns go to handler and on to the scroll area
    // around the node.
    explicit PointerReceiverComponent(PointerHandler handler = {}, PointerHandler wheelHandler = {});
    void SetHandler(PointerHandler handler);
    void SetWheelHandler(PointerHandler wheelHandler);
    // Given, handler also gets a Dwell event once the pointer stayed this long (Visual2DComponent::DwellSeconds).
    void SetDwellSeconds(std::optional<double> seconds) noexcept;
    // Every other pointer event goes to the one handler.
    void OnPointerEnter(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerLeave(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerMove(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerWheel(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerPress(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerClick(const PointerEvent& event, std::vector<Action>& actions) override;
    void OnPointerDwell(const PointerEvent& event, std::vector<Action>& actions) override;
    [[nodiscard]] std::optional<double> DwellSeconds() const noexcept override;
    [[nodiscard]] bool UsesWheel() const noexcept override;

private:
    void Forward(const PointerEvent& event, std::vector<Action>& actions);
    PointerHandler handler_;
    PointerHandler wheelHandler_;
    std::optional<double> dwellSeconds_;
};

using AnimationHandler = std::function<void(Visual2DNode&, double)>;

class AnimatorComponent final : public Visual2DComponent
{
public:
    explicit AnimatorComponent(AnimationHandler handler = {});
    void SetHandler(AnimationHandler handler);
    void Update(double elapsedSeconds) override;

private:
    AnimationHandler handler_;
};

class ButtonBehaviorComponent final : public Visual2DComponent
{
public:
    void OnPointerClick(const PointerEvent& event, std::vector<Action>& actions) override;
};

class ToggleBehaviorComponent final : public Visual2DComponent
{
public:
    explicit ToggleBehaviorComponent(bool checked = false);
    [[nodiscard]] bool IsChecked() const noexcept;
    void SetChecked(bool checked) noexcept;

    void AppendDrawPackets(
        std::vector<DrawPacket>& packets) const override;
    void OnPointerClick(const PointerEvent& event, std::vector<Action>& actions) override;

private:
    bool checked_{};
};

} // namespace PhantomCore

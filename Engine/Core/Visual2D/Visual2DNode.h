#pragma once

// Backend-neutral 2D visual tree. A Visual2DNode is a concrete component host;
// sprites and widgets are component combinations rather than subclasses.

#include "Input/Input.h"
#include "Input/TextInputHost.h"
#include "System/Borrowed.h"
#include "System/LazyValue.h"
#include "System/TransformNode.h"
#include "Text/CaretGeometry.h"

#include "../../Math/Math.h"
#include <Contract/ContractFailure.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>


namespace PhantomCore
{
using NodeId = std::uint64_t;

// Hands out the node ids of one scope, starting at 1 (0 means no node) and never reusing one. The object
// that owns the scope owns the source as a value member: ScreenVisual2DManager for all of its canvases, so an
// Action's source or an input router's node id never matches a node of another of its canvases, and a
// standalone Visual2DCanvas for its own tree. Every node of the scope borrows it; the owner declares it before
// the nodes, so it outlives them. Atomic so that nodes of one scope may be created on more than one thread.
class NodeIdSource final
{
public:
    NodeIdSource() = default;
    NodeIdSource(const NodeIdSource&) = delete;
    NodeIdSource& operator=(const NodeIdSource&) = delete;

    [[nodiscard]] NodeId Next() noexcept
    {
        return next_.fetch_add(1, std::memory_order_relaxed);
    }
    // Counts nodes taken out of a tree of this source (RemoveChild), so a holder of node pointers can tell when to
    // look them up again.
    void NoteRemoval() noexcept
    {
        removals_.fetch_add(1, std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t Removals() const noexcept
    {
        return removals_.load(std::memory_order_relaxed);
    }
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

private:
    std::atomic<NodeId> next_{1};
    std::atomic<std::uint64_t> removals_{};
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

struct ImageHandle
{
    std::uint64_t value{};

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return value != 0;
    }
};

// How far a file image is: its file is still being read (it draws nothing yet), or its texture is there.
enum class ImagePreparation : std::uint8_t { Pending, Ready };
// That, or why the image was not read: it draws nothing and never will.
using ImagePreparationStatus = std::variant<ImagePreparation, std::string>;

struct Point
{
    float x{};
    float y{};
};

struct Size
{
    float width{};
    float height{};
};

struct Rect
{
    float x{};
    float y{};
    float width{};
    float height{};

    [[nodiscard]] bool Contains(Point point) const noexcept;
};

struct Color
{
    float red{};
    float green{};
    float blue{};
    float alpha{1.0F};
};

struct VisualStyle
{
    Color normal{0.20F, 0.22F, 0.27F, 1.0F};
    Color hovered{0.28F, 0.32F, 0.40F, 1.0F};
    Color pressed{0.12F, 0.16F, 0.24F, 1.0F};
    Color disabled{0.14F, 0.14F, 0.16F, 0.65F};
    ImageHandle normalImage{};
    ImageHandle hoveredImage{};
    ImageHandle pressedImage{};
    ImageHandle disabledImage{};
};

// An image drawn in three slices: its left and right ends (source pixels wide) keep their shape and scale with the
// drawn height, and only the middle stretches across. Without ends (both 0) the image stretches whole.
struct ImageSlices
{
    float left{};
    float right{};
    // The image's size in pixels; the ends need it to know their share of the image.
    Size source{};

    // The image keeps at least this much of its width (pixels) for the middle.
    static constexpr float MiddlePixels = 1.0F;

    [[nodiscard]] bool Sliced() const noexcept
    {
        const bool ends = left > 0.0F || right > 0.0F;
        return ends && source.width > 0.0F && source.height > 0.0F;
    }
    // The ends as they are drawn: when together they would cover the image (or overlap), both shrink by the same
    // ratio until MiddlePixels are left between them, so the middle never reads past an end.
    [[nodiscard]] ImageSlices Fitted() const noexcept
    {
        const float room = source.width - MiddlePixels;
        const float ends = left + right;
        if (ends <= room || ends <= 0.0F)
            return *this;
        const float ratio = room > 0.0F ? room / ends : 0.0F;
        return {left * ratio, right * ratio, source};
    }
};

enum class Anchor : std::uint8_t
{
    TopLeft,
    TopCenter,
    TopRight,
    MiddleLeft,
    Center,
    MiddleRight,
    BottomLeft,
    BottomCenter,
    BottomRight,
};

enum class TextAlignment : std::uint8_t
{
    Leading,
    Center,
    Trailing,
};

enum class TextFontSource : std::uint8_t
{
    Default,
    System,
    File,
    // A font file's bytes in memory, for example a resource of the executable.
    Memory,
};

// Keeps font selection backend-neutral. Render backends resolve a system
// family, a font file or font bytes into their native font handle and cache the result.
struct TextFont
{
    TextFontSource source{TextFontSource::Default};
    // The family name (System) or the file path (File); Default and Memory do not read it.
    std::wstring value;
    // The whole font file (Memory), borrowed, never copied. The owner keeps the bytes alive and unchanged
    // until the font handle made from them and every layout that uses it are gone. The D3D12 Visual2D
    // renderer keeps each font it resolves until it shuts down, so bytes given to Visual2D must outlive the
    // renderer: an executable resource, which lives as long as the process, does. Two Memory fonts are the
    // same font when they name the same bytes (address and size).
    std::span<const std::byte> bytes;

    [[nodiscard]] friend bool operator==(const TextFont& left, const TextFont& right) noexcept
    {
        const bool sameBytes = left.bytes.data() == right.bytes.data() && left.bytes.size() == right.bytes.size();
        return left.source == right.source && left.value == right.value && sameBytes;
    }
};

// A font for some code points: a text holding any code point in [first, last] uses font.
struct TextFontRule
{
    char32_t first{};
    char32_t last{};
    TextFont font;

    [[nodiscard]] friend bool operator==(const TextFontRule&, const TextFontRule&) = default;
};

// The fonts of a game whose faces cover different scripts, as a value: one font for a whole text, so a mixed title
// never switches faces inside a word (for example a Latin face, and a CJK one once Hangul, kana or Han appear).
// A control style holds one and asks it again whenever its text changes.
struct TextFontSet
{
    TextFont base;
    // Tried in order; the first rule with a code point of the text wins, else base.
    std::vector<TextFontRule> rules;

    [[nodiscard]] const TextFont& For(std::wstring_view text) const noexcept;
    [[nodiscard]] friend bool operator==(const TextFontSet&, const TextFontSet&) = default;
};

// Immutable content/style shared by draw packets.
struct TextContent
{
    std::wstring value;
    TextFont font;
    float fontSize{18.0F};
    TextAlignment alignment{TextAlignment::Leading};
    std::uint16_t fontWeight{400};
};
using TextContentHandle = std::shared_ptr<const TextContent>;

// What the renderer measured of a text it drew, in logical units; empty until then. It is published on the engine
// thread that also runs Visual2D Update/Submit. Shared by the component that asks and the packets it makes, which a
// frame can keep after the component is gone.
struct TextMeasurement
{
    std::optional<Size> size;
    // Set by the asker before the first draw: the renderer then also publishes where the caret may stand, in
    // logical units from the start of the laid-out line (see TextVisualComponent::SetCaretStopsRequested).
    bool caretStopsRequested{};
    std::vector<CaretStop> caretStops;
};
using TextMeasurementHandle = std::shared_ptr<TextMeasurement>;

struct RectanglePrimitive
{
    Rect bounds{};
    Color color{};
    float cornerRadius{};
};

// The kinds of draw packet and the data only that kind uses.
struct RectanglePacket
{
    float cornerRadius{};
};

// Two colours for an image's dark and light, drawn instead of the image's own colours (a gradient map). What is
// baked into the image, such as a label on a button, keeps its contrast in the new colours, and the image's alpha
// still gives the shape. Colours and levels are drawn to the nearest 1/255.
struct ImageDuotone
{
    // What the image's dark and its light become. Their alpha multiplies the shape's.
    Color dark{0.0F, 0.0F, 0.0F, 1.0F};
    Color light{1.0F, 1.0F, 1.0F, 1.0F};
    // A pixel's luminance (Rec. 709 weights of its stored colour) at or below darkLevel draws `dark`, at or above
    // lightLevel draws `light`, and the two mix evenly between the levels. 0 and 1 mix over the whole range.
    float darkLevel{0.0F};
    float lightLevel{1.0F};
    // The image's alpha that already draws opaque: alpha from 0 to this is stretched to 0..1, so 0.5 makes a
    // half-transparent image a solid shape. 1 keeps the image's alpha.
    float opaqueAlpha{1.0F};
};

struct ImagePacket
{
    ImageHandle image{};
    Float2 uvScale{1.0F, 1.0F};
    Float2 uvOffset{};
    float cornerRadius{};
    // Clockwise quarter turns of the image on screen (taken modulo 4); the packet's bounds are the rectangle it
    // covers after the turn. An odd turn lays the image's width along the bounds' height: a vertical skin part
    // drawn across a horizontal lane.
    std::uint8_t quarterTurns{};
    // The colours to draw instead of the image's own; the packet's colour multiplies the result as it does the image.
    std::optional<ImageDuotone> duotone{};
};

struct TextPacket
{
    TextContentHandle text;
    Point textOffset{};
    // Where the renderer publishes the size; null when nobody asks.
    TextMeasurementHandle measurement;
};

// Immutable local geometry is shared across frames; tree collection copies
// only this handle. Primitive order, transform and clipping are preserved.
struct RectangleBatchPacket
{
    // Shared on purpose: this is the handle the paragraph above says collection copies; the rectangles stay immutable.
    std::shared_ptr<const std::vector<RectanglePrimitive>> rectangles;
};

using DrawPacketContent = std::variant<RectanglePacket, ImagePacket, TextPacket, RectangleBatchPacket>;

// Bounds are local to the node. nodeTransform maps those local coordinates
// into the Canvas; render backends never traverse or own the node tree.
struct DrawPacket
{
    Rect bounds{};
    Float4x4 nodeTransform{};
    Color color{};
    // Optional axis-aligned clip rectangle in Canvas coordinates. Core
    // resolves nested node-local clips before packets reach a backend.
    std::optional<Rect> clipBounds;
    DrawPacketContent content;
};

inline std::size_t DrawPrimitiveCount(std::span<const DrawPacket> packets) noexcept
{
    std::size_t count = 0;
    for (const auto &packet : packets)
    {
        const auto* batch = std::get_if<RectangleBatchPacket>(&packet.content);
        count += batch != nullptr ? (batch->rectangles ? batch->rectangles->size() : 0) : 1;
    }
    return count;
}

// Visits each packet in order, a rectangle batch as one Rectangle packet per primitive.
template<class Visitor>
void ForEachDrawPrimitive(std::span<const DrawPacket> packets, Visitor &&visitor)
{
    for (const auto &packet : packets)
    {
        const auto* batch = std::get_if<RectangleBatchPacket>(&packet.content);
        if (batch == nullptr)
        {
            visitor(packet);
            continue;
        }
        if (!batch->rectangles)
            continue;
        DrawPacket primitive;
        primitive.nodeTransform = packet.nodeTransform;
        primitive.clipBounds = packet.clipBounds;
        for (const auto &rectangle : *batch->rectangles)
        {
            primitive.bounds = rectangle.bounds;
            primitive.color = rectangle.color;
            primitive.content = RectanglePacket{rectangle.cornerRadius};
            visitor(primitive);
        }
    }
}

// Names the kinds of PointerEvent, in the order of PointerEvent::Kind.
enum class PointerEventType : std::uint8_t
{
    Enter,
    Leave,
    Move,
    Wheel,
    Press,
    Release,
    Click,
    Dwell,
};

enum class PointerButton : std::uint8_t
{
    Left,
    Right,
    Middle,
};

// One pointer event for a node, with the data only that kind carries.
class Visual2DOverlayLayer;

struct PointerEvent
{
    struct Enter
    {
    };
    struct Leave
    {
    };
    struct Move
    {
    };
    struct Wheel
    {
        float delta{};
    };
    struct Press
    {
        PointerButton button{PointerButton::Left};
    };
    struct Release
    {
        PointerButton button{PointerButton::Left};
    };
    struct Click
    {
        PointerButton button{PointerButton::Left};
    };
    // The pointer stayed on the node (or a node inside it) for the time a component of it gave (DwellSeconds). A
    // stay calls every component once, in the event that first reaches its time.
    struct Dwell
    {
        // How long the pointer stayed, and how long it had when the event before went out (empty for the first).
        double staySeconds{};
        std::optional<double> reportedSeconds;

        [[nodiscard]] bool Reaches(const double seconds) const noexcept
        {
            const bool reported = reportedSeconds.has_value() && seconds <= *reportedSeconds;
            return seconds <= staySeconds && !reported;
        }
    };
    using Kind = std::variant<Enter, Leave, Move, Wheel, Press, Release, Click, Dwell>;

    Kind kind;
    Point canvasPosition{};
    Point localPosition{};
    std::int64_t timestampTicks{};
    // The overlay layer of the event's Canvas, borrowed for the call: a control opens its popup there. Null for an
    // event made outside the input router.
    Visual2DOverlayLayer* overlays{};

    [[nodiscard]] PointerEventType Type() const noexcept
    {
        return static_cast<PointerEventType>(kind.index());
    }
    // The button of a Press, Release or Click; empty for another kind.
    [[nodiscard]] std::optional<PointerButton> Button() const noexcept
    {
        if (const auto* press = std::get_if<Press>(&kind))
            return press->button;
        if (const auto* release = std::get_if<Release>(&kind))
            return release->button;
        if (const auto* click = std::get_if<Click>(&kind))
            return click->button;
        return std::nullopt;
    }
    // The wheel turn of a Wheel event; empty for another kind.
    [[nodiscard]] std::optional<float> WheelDelta() const noexcept
    {
        const auto* wheel = std::get_if<Wheel>(&kind);
        return wheel != nullptr ? std::optional<float>{wheel->delta} : std::nullopt;
    }
};
static_assert(std::variant_size_v<PointerEvent::Kind> == static_cast<std::size_t>(PointerEventType::Dwell) + 1);

// Names the kinds of Action, in the order of Action::Change.
enum class ActionType : std::uint8_t
{
    Clicked,
    ValueChanged,
    SelectionChanged,
    TextChanged,
    TextSubmitted,
    TextCanceled,
    FocusChanged,
    ValueCommitted,
    Dismissed,
};

// What a behavior component reports, with the data only that kind carries.
struct Action
{
    struct Clicked
    {
    };
    // Values are doubles so an integer field's number arrives whole (exact up to 2^53).
    struct ValueChanged
    {
        double value{};
    };
    struct SelectionChanged
    {
        std::size_t index{};
    };
    // The committed text of a text field changed (typing, a commit, a paste, a cut).
    struct TextChanged
    {
    };
    // Enter in a text field; the field keeps the keyboard focus.
    struct TextSubmitted
    {
    };
    // Escape in a text field that had no composition; the field then lost the keyboard focus.
    struct TextCanceled
    {
    };
    struct FocusChanged
    {
        bool gained{};
    };
    // A value a control changed continuously (ValueChanged while dragging) is final.
    struct ValueCommitted
    {
        double value{};
    };
    // A popup, menu or dialog closed without a choice.
    struct Dismissed
    {
    };
    // The fixed words every control reports with; a new control picks from them instead of adding a kind. The
    // value itself is read from the source node's control.
    using Change = std::variant<Clicked, ValueChanged, SelectionChanged, TextChanged, TextSubmitted, TextCanceled,
                                FocusChanged, ValueCommitted, Dismissed>;

    NodeId source{};
    Change change;
    std::int64_t timestampTicks{};

    [[nodiscard]] ActionType Type() const noexcept
    {
        return static_cast<ActionType>(change.index());
    }
    // The new value of a ValueChanged or ValueCommitted action; empty for another kind.
    [[nodiscard]] std::optional<double> Value() const noexcept
    {
        if (const auto* committed = std::get_if<ValueCommitted>(&change))
            return committed->value;
        const auto* changed = std::get_if<ValueChanged>(&change);
        return changed != nullptr ? std::optional<double>{changed->value} : std::nullopt;
    }
    // The new index of a SelectionChanged action; empty for another kind.
    [[nodiscard]] std::optional<std::size_t> SelectedIndex() const noexcept
    {
        const auto* selected = std::get_if<SelectionChanged>(&change);
        return selected != nullptr ? std::optional<std::size_t>{selected->index} : std::nullopt;
    }
    // Whether a FocusChanged action gained the focus; empty for another kind.
    [[nodiscard]] std::optional<bool> FocusGained() const noexcept
    {
        const auto* focus = std::get_if<FocusChanged>(&change);
        return focus != nullptr ? std::optional<bool>{focus->gained} : std::nullopt;
    }
};
static_assert(std::variant_size_v<Action::Change> == static_cast<std::size_t>(ActionType::Dismissed) + 1);

// Where a Canvas lies in the window: maps its centered, Y-up logical points to top-left client pixels.
struct CanvasScreenPlacement
{
    Size logicalSize{};
    float pixelScale{1.0F};
    Point screenOrigin{};

    [[nodiscard]] Point ToScreen(const Point canvasPoint) const noexcept
    {
        return {screenOrigin.x + (canvasPoint.x + logicalSize.width * 0.5F) * pixelScale,
                screenOrigin.y + (logicalSize.height * 0.5F - canvasPoint.y) * pixelScale};
    }
};

// What the focused component may use during one Visual2DKeyboardRouter::Process. It lives on the stack of that
// call; a component never keeps it or the host.
struct KeyboardContext
{
    // The window's text input host; null without a window (offscreen runs and tests).
    ITextInputHost* host{};
    // The placement of the focused node's Canvas.
    CanvasScreenPlacement placement{};
    // Set by the component to give up the focus after its turn or the event it handles (Escape).
    bool releaseFocus{};
    // Set by the component when it commits its own copy of a composition and cancels the IME's; the router then
    // drops a result the IME still sends for it.
    bool committedComposition{};
};

class Visual2DNode;
class Visual2DCanvas;
class Visual2DInputRouter;
class Visual2DKeyboardRouter;

class Visual2DComponent
{
public:
    virtual ~Visual2DComponent();

    Visual2DComponent(const Visual2DComponent&) = delete;
    Visual2DComponent& operator=(const Visual2DComponent&) = delete;

    [[nodiscard]] Visual2DNode& Owner() noexcept;
    [[nodiscard]] const Visual2DNode& Owner() const noexcept;

    virtual void Update(double elapsedSeconds);
    virtual void AppendDrawPackets(std::vector<DrawPacket>& packets) const;
    [[nodiscard]] virtual bool HitTest(Point localPosition) const;
    // One callback per pointer event; the input router calls the one for the event it dispatches. Each does
    // nothing unless a component overrides it.
    virtual void OnPointerEnter(const PointerEvent& event, std::vector<Action>& actions);
    virtual void OnPointerLeave(const PointerEvent& event, std::vector<Action>& actions);
    virtual void OnPointerMove(const PointerEvent& event, std::vector<Action>& actions);
    virtual void OnPointerWheel(const PointerEvent& event, std::vector<Action>& actions);
    virtual void OnPointerPress(const PointerEvent& event, std::vector<Action>& actions);
    virtual void OnPointerRelease(const PointerEvent& event, std::vector<Action>& actions);
    virtual void OnPointerClick(const PointerEvent& event, std::vector<Action>& actions);
    // The pointer stayed for DwellSeconds. Unlike the others it is called only on a component that gives a time.
    virtual void OnPointerDwell(const PointerEvent& event, std::vector<Action>& actions);
    // How long the pointer must stay on this component's node, or on a node inside it, before OnPointerDwell; empty
    // (unless a component overrides it) for never.
    // - Called once per stay. Several components, on one node or on ancestors, are each called at their own time.
    // - Moving inside the node keeps the stay. Leaving it ends the stay, and so does the pointed node when it or an
    //   ancestor is hidden or disabled.
    // - 0 or less is reached in the Process the pointer arrives in.
    // - The router reads it when it hit tests. A time changed during a stay counts from the stay's start: one already
    //   reached is called at the next hit test, and a component already called is called again only for a later
    //   time. A hit test that finds no time on the node forgets its stay, and a time given after that starts anew.
    [[nodiscard]] virtual std::optional<double> DwellSeconds() const noexcept;
    // The node stopped being pressed however that happened: a release, the input router's Reset, or the node
    // hidden or disabled. A component that holds a drag ends it here. Does nothing unless a component overrides it.
    virtual void OnPressEnded() noexcept;
    // A wheel turn goes to the node under the pointer and then up through its ancestors, and stops at the first node
    // with a component that uses it: a control that the wheel changes (a slider), or a scroll area that can scroll
    // (it keeps the turn at its end too, so an outer area does not move). A button or a row does not use it, so
    // the turn over it scrolls the area around it. False unless a component overrides it.
    [[nodiscard]] virtual bool UsesWheel() const noexcept;
    // A node one of whose components passes the wheel lets a turn over it reach what lies below it instead (an
    // overlay's scrim over a list the content belongs to). False unless a component overrides it.
    [[nodiscard]] virtual bool PassesWheel() const noexcept;
    // Keyboard focus (see Visual2DKeyboardRouter). A component that accepts it makes its node focusable; the
    // router calls the others only on the focused node. Each does nothing unless a component overrides it.
    [[nodiscard]] virtual bool AcceptsKeyboardFocus() const noexcept;
    // Whether the focused node composes text with the IME (a text field). Otherwise the router records its keys
    // and characters with the IME off (ITextInputHost::ActivateKeys). False unless a component overrides it.
    [[nodiscard]] virtual bool ComposesText() const noexcept;
    // Whether Enter, Escape and the arrows of this Update are the Scene's although the node has the focus, asked
    // after the Update's text events. False unless a component overrides it.
    [[nodiscard]] virtual bool LeavesScreenKeys() const noexcept;
    virtual void OnKeyboardFocusGained(KeyboardContext& context, std::vector<Action>& actions);
    // commitComposition: keep the composition as text (a click elsewhere, Blur), or drop it (the node was hidden).
    virtual void OnKeyboardFocusLost(bool commitComposition, KeyboardContext& context, std::vector<Action>& actions);
    // Once in each Process while focused, before this Update's text events.
    virtual void OnKeyboardTurn(KeyboardContext& context, std::vector<Action>& actions);
    virtual void OnTextInput(const TextInputEvent& event, KeyboardContext& context, std::vector<Action>& actions);

protected:
    Visual2DComponent() = default;

private:
    friend class Visual2DNode;
    friend class Visual2DInputRouter;
    // DwellSeconds with a time below zero as zero.
    [[nodiscard]] std::optional<double> DwellTime() const noexcept;
    // The router's callback for a Dwell event: calls OnPointerDwell when this component's time is one it reports.
    void DispatchDwell(const PointerEvent& event, std::vector<Action>& actions);
    // The node that holds this component. A removed component is destroyed while that node is still alive,
    // deferred removals included (DestroyRetired destroys components before nodes).
    Borrowed<Visual2DNode> owner_;
    std::unique_ptr<Visual2DComponent> retiredNext_;
    bool updatePending_{};
    // Pointer dispatch has its own mark, so an Update that dispatches pointer input keeps its own visits.
    bool pointerPending_{};
};

class Visual2DNode final
{
public:
    // The node takes its id from nodeIds and keeps borrowing it for the children it creates. nodeIds must
    // outlive the node (see NodeIdSource for who owns it).
    explicit Visual2DNode(NodeIdSource& nodeIds, std::string name = {});
    ~Visual2DNode();

    Visual2DNode(const Visual2DNode&) = delete;
    Visual2DNode& operator=(const Visual2DNode&) = delete;

    // Unique among the nodes of this node's NodeIdSource.
    [[nodiscard]] NodeId Id() const noexcept;
    // The source this node's ids come from, for a node made to be passed to AddChild.
    [[nodiscard]] NodeIdSource& NodeIds() noexcept;
    [[nodiscard]] const std::string& Name() const noexcept;
    void SetName(std::string name);
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    [[nodiscard]] TransformNode& Transform() noexcept;
    [[nodiscard]] const TransformNode& Transform() const noexcept;
    // Position is measured from the selected parent/anchor to this node's
    // normalized Pivot. It is converted to the Transform's lower-left
    // position whenever position, size or Pivot changes.
    [[nodiscard]] Point Position() const noexcept;
    void SetPosition(Point position);
    [[nodiscard]] Size NodeSize() const noexcept;
    void SetSize(Size size);
    [[nodiscard]] Point Pivot() const noexcept;
    void SetPivot(Point normalizedPivot);
    [[nodiscard]] Rect Bounds() const noexcept;
    void SetBounds(Rect bounds);
    [[nodiscard]] Rect BoundsInCanvas() const;
    // A node-local rectangle in Canvas coordinates (its bounding box when the node is rotated).
    [[nodiscard]] Rect MapLocalRectToCanvas(Rect localRect) const;

    [[nodiscard]] std::int32_t ZIndex() const noexcept;
    void SetZIndex(std::int32_t zIndex) noexcept;
    [[nodiscard]] bool IsVisible() const noexcept;
    // Hiding or disabling a node also ends every press (and drag) in its subtree (EndPresses).
    void SetVisible(bool visible) noexcept;
    [[nodiscard]] bool IsEnabled() const noexcept;
    void SetEnabled(bool enabled) noexcept;
    // Ends every press in this subtree at once: drags stop, put their values back and report nothing; nothing stays
    // hovered. For a panel that closes while the pointer may still hold one of its controls.
    void EndPresses() noexcept;
    [[nodiscard]] const std::optional<Rect>& ClipRect() const noexcept;
    // Clips this node's complete subtree to a node-local rectangle.
    // Set {0, 0, width, height} to clip children to the node bounds.
    void SetClipRect(Rect localRect);
    void ClearClipRect() noexcept;
    [[nodiscard]] bool IsHovered() const noexcept;
    [[nodiscard]] bool IsPressed() const noexcept;

    [[nodiscard]] Visual2DNode* Parent() noexcept;
    [[nodiscard]] const Visual2DNode* Parent() const noexcept;
    [[nodiscard]] const std::vector<std::unique_ptr<Visual2DNode>>&
        Children() const noexcept;
    // How many times the paint order of the children was made: adding, removing and re-ordering children only mark it
    // stale, and drawing or hit testing makes it once.
    [[nodiscard]] std::size_t PaintOrderBuilds() const noexcept
    {
        return paintOrder_.Made();
    }
    // The node of this subtree (this one included) with id; null when there is none.
    [[nodiscard]] Visual2DNode* Find(NodeId id) noexcept;
    [[nodiscard]] const Visual2DNode* Find(NodeId id) const noexcept;
    // The child must be unattached and take its id from this node's NodeIds().
    Visual2DNode& AddChild(std::unique_ptr<Visual2DNode> child);
    [[nodiscard]] Visual2DNode& CreateChild(std::string name = {});
    [[nodiscard]] bool RemoveChild(NodeId id) noexcept;

    template <typename ComponentType, typename... ArgumentTypes>
        requires std::is_base_of_v<Visual2DComponent, ComponentType>
    ComponentType& AddComponent(ArgumentTypes&&... arguments)
    {
        if (GetComponent<ComponentType>() != nullptr)
        {
            FailContract(
                "A Visual2D node cannot contain the same component type twice.");
        }
        auto component = std::make_unique<ComponentType>(
            std::forward<ArgumentTypes>(arguments)...);
        component->owner_ = Borrowed<Visual2DNode>(*this);
        ComponentType& result = *component;
        components_.push_back(std::move(component));
        return result;
    }

    template <typename ComponentType>
        requires std::is_base_of_v<Visual2DComponent, ComponentType>
    [[nodiscard]] ComponentType* GetComponent() noexcept
    {
        return FindComponent<ComponentType>(components_);
    }

    template <typename ComponentType>
        requires std::is_base_of_v<Visual2DComponent, ComponentType>
    [[nodiscard]] const ComponentType* GetComponent() const noexcept
    {
        return FindComponent<const ComponentType>(components_);
    }

    template <typename ComponentType>
        requires std::is_base_of_v<Visual2DComponent, ComponentType>
    [[nodiscard]] bool RemoveComponent() noexcept
    {
        for (auto iterator = components_.begin();
            iterator != components_.end(); ++iterator)
        {
            if (dynamic_cast<ComponentType*>(iterator->get()) != nullptr)
            {
                auto removed = std::move(*iterator);
                components_.erase(iterator);
                RetireComponent(std::move(removed));
                return true;
            }
        }
        return false;
    }

private:
    friend class Visual2DCanvas;
    friend class Visual2DInputRouter;
    friend class Visual2DKeyboardRouter;
    friend class Visual2DOverlayLayer;

    struct HitResult
    {
        // A node of the tested tree, valid until the tree changes.
        Borrowed<Visual2DNode> node;
        Point localPosition{};
    };

    // skip: a node whose subtree the test passes over (what lies below it is found).
    [[nodiscard]] HitResult HitTest(
        Point canvasPosition,
        const std::optional<Rect>& inheritedClip = std::nullopt,
        const Visual2DNode* skip = nullptr);
    // Empty when the transform cannot be inverted or the point does not reach the node's plane.
    [[nodiscard]] std::optional<Point> MapCanvasPointToLocal(
        Point canvasPosition) const noexcept;

    // Defers removals under one tree root while an Update or an input-router Process runs on it. A removed node
    // or component leaves the tree at once, but this context destroys it when it ends, so a callback may remove
    // its own node, a sibling or an ancestor. It lives on the stack of the call that opened it (see
    // RemovalScope), which outlives every callback it runs.
    struct RemovalContext final
    {
        explicit RemovalContext(Visual2DNode& owner) noexcept;
        ~RemovalContext();
        RemovalContext(const RemovalContext&) = delete;
        RemovalContext& operator=(const RemovalContext&) = delete;

        Visual2DNode& root; // style-allow(reference-member): one Update or Process call
        bool running{true};
        // An Update is running in this context; a second Update of the same tree from a callback is an error.
        bool updating{};
        std::size_t removalRevision{};
        std::unique_ptr<Visual2DComponent> components;
        // Not owned: the last element of the chain above, kept so that appending is constant time.
        Visual2DComponent* componentTail{};
        std::unique_ptr<Visual2DNode> nodes;
        // Not owned: as componentTail, for the chain of nodes.
        Visual2DNode* nodeTail{};
        // Lends this object to Borrowed (see BorrowAnchor).
        [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
        {
            return borrows_;
        }

      private:
        // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
        [[msvc::no_unique_address]] BorrowAnchor borrows_;
    };

    // Opens a RemovalContext on root for its own lifetime, or joins the one an Update or Process further up the
    // stack already holds open there; that outer call then destroys the removals when it ends.
    class RemovalScope final
    {
    public:
        // update marks an Update; a second Update of the same root while one runs breaks the contract (FailContract).
        RemovalScope(Visual2DNode& root, bool update);
        ~RemovalScope();
        RemovalScope(const RemovalScope&) = delete;
        RemovalScope& operator=(const RemovalScope&) = delete;

        [[nodiscard]] RemovalContext& Context() noexcept;

    private:
        // Set when this scope opened the context; empty when it joined an outer one.
        std::optional<RemovalContext> owned_;
        // owned_ or the joined context, which the outer call keeps alive past this scope.
        Borrowed<RemovalContext> context_;
        // The joined context's updating flag, restored when this scope ends.
        bool joinedUpdating_{};
    };

    // The callback of Visual2DComponent for one pointer event.
    using PointerCallback = void (Visual2DComponent::*)(const PointerEvent&, std::vector<Action>&);

    void UpdateRecursive(double elapsedSeconds);
    void UpdateRecursive(double elapsedSeconds, RemovalContext& context);
    [[nodiscard]] RemovalContext* ActiveRemovals() noexcept;
    [[nodiscard]] bool HasRetiredAncestor() const noexcept;
    void RetireComponent(std::unique_ptr<Visual2DComponent> component) noexcept;
    static void DestroyRetired(RemovalContext& context) noexcept;
    void CollectDrawPackets(
        std::vector<DrawPacket>& packets,
        const std::optional<Rect>& inheritedClip = std::nullopt) const;
    // Calls callback with event on each component present when dispatch starts. Stops when a callback removes
    // this node or an ancestor; context must be the one open on this node's root.
    void DispatchPointerEvent(
        PointerCallback callback,
        const PointerEvent& event,
        std::vector<Action>& actions,
        const RemovalContext& context);
    void InvalidatePaintOrder() noexcept;
    // The children in paint order (by z index, creation order among equals), made again after a change.
    [[nodiscard]] const std::vector<Visual2DNode*>& PaintOrder() const;
    // The first component of type Wanted among components (Wanted is const for a node that is read), or null.
    template <typename Wanted, typename Components>
    [[nodiscard]] static Wanted* FindComponent(Components& components) noexcept
    {
        for (const std::unique_ptr<Visual2DComponent>& component : components)
        {
            if (auto* result = dynamic_cast<Wanted*>(component.get()))
            {
                return result;
            }
        }
        return nullptr;
    }
    // The node of node's subtree (node included) with id, or null: Find for a node that is changed or read.
    template <typename Node>
    [[nodiscard]] static Node* FindIn(Node& node, NodeId id) noexcept;
    void SetHovered(bool hovered) noexcept;
    void SetPressed(bool pressed) noexcept;
    void UpdateTransformLayout() noexcept;

    // Borrowed from the scope's owner, which outlives the node (see NodeIdSource).
    Borrowed<NodeIdSource> nodeIds_;
    const NodeId id_;
    std::string name_;
    TransformNode transform_;
    Point position_{};
    Size size_{};
    Point pivot_{};
    std::int32_t zIndex_{};
    // The node whose children_ owns this node; RemoveChild clears it when it detaches this node.
    Borrowed<Visual2DNode> parent_;
    // The RemovalContext on the stack of a running Update or Process: set on its root and on each node it
    // defers. The context clears the root's pointer and destroys the deferred nodes when it ends, so it
    // outlives both.
    Borrowed<RemovalContext> activeRemovals_;
    std::unique_ptr<Visual2DNode> retiredNext_;
    bool retired_{};
    bool updatePending_{};
    std::vector<std::unique_ptr<Visual2DNode>> children_;
    LazyValue<std::vector<Visual2DNode*>> paintOrder_;
    std::vector<std::unique_ptr<Visual2DComponent>> components_;
    std::optional<Rect> clipRect_;
    bool visible_{true};
    bool enabled_{true};
    bool hovered_{};
    bool pressed_{};
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

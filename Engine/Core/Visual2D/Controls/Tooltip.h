#pragma once

// The hint of the control under the pointer: when it appears, where, and its plate. It appears after the pointer
// rests on a control with a hint, at once when the pointer moves straight from one hint to the next, and hides on a
// press, a wheel turn or a key (and stays hidden on that control until the pointer leaves it). It is drawn in its
// Canvas's overlay layer (Hint tier) and takes no pointer: what lies under it still gets the pointer.
// The input router measures the time and tells when to look for the control again, so a pointer at rest costs no search.

#include "Visual2D/Controls/ControlStyle.h"
#include "Visual2D/Visual2DOverlayLayer.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>


namespace PhantomCore
{
class Visual2DCanvas;
class Visual2DInputRouter;

// Where the plate goes: under its control (above it when there is no room), or to its right (under it when there is
// no room there).
enum class TooltipSide : std::uint8_t
{
    Below,
    Right,
};

// What joins a key chip to the one before it: nothing (the first), a chord ("+": pressed together) or an
// alternative ("/": either one). The style holds each join's text and width.
enum class TooltipJoin : std::uint8_t
{
    None,
    Chord,
    Alternative,
};

// One key chip of a shortcut.
struct TooltipKey
{
    std::wstring text;
    TooltipJoin joinBefore{TooltipJoin::None};

    [[nodiscard]] friend bool operator==(const TooltipKey&, const TooltipKey&) = default;
};

// One coloured band: its text centred on its fill. textColor replaces the style's band text colour, for a fill the
// style's colour does not read on.
struct TooltipBand
{
    std::wstring text;
    Color fill{};
    std::optional<Color> textColor;

    // Same text and the same colours, channel by channel.
    [[nodiscard]] friend bool operator==(const TooltipBand& left, const TooltipBand& right) noexcept;
};

struct TooltipContent
{
    std::wstring label;
    // Key chips after the label and the note. How a shortcut's text splits into chips is the game's.
    std::vector<TooltipKey> keys;
    // A lighter note after the label.
    std::wstring note;
    // Bands stacked from the top down under the label, note and keys, each as wide as the plate's inside. Their
    // height and text are the style's band values whether the hint is large or not, like the key chips.
    std::vector<TooltipBand> bands;
    TooltipSide side{TooltipSide::Below};
    // The style's large text and plate, for a hint of several lines.
    bool large{};

    [[nodiscard]] bool Empty() const noexcept;
    [[nodiscard]] friend bool operator==(const TooltipContent&, const TooltipContent&) = default;
};

// The text size, line height and widest plate of one size of hint. A label alone breaks into lines at the plate's
// width.
struct TooltipScale
{
    float textSize{13.0F};
    float lineHeight{18.0F};
    float maximumWidth{300.0F};
};

struct TooltipStyle
{
    Color plate{0.10F, 0.17F, 0.33F, 1.0F};
    // The label's and the note's faces, weights and colours; their sizes come from the scale.
    ControlTextStyle label{};
    ControlTextStyle note{};
    TooltipScale regular{};
    TooltipScale large{15.0F, 21.0F, 380.0F};
    // A key chip: its text, fill, the line along its top, height, narrowest width and room beside the text.
    ControlTextStyle key{};
    Color keyFill{1.0F, 1.0F, 1.0F, 0.14F};
    Color keyLine{1.0F, 1.0F, 1.0F, 0.26F};
    float keyLineThickness{2.0F};
    float keyHeight{20.0F};
    float keyMinimumWidth{20.0F};
    float keyPadding{5.0F};
    // The text between chips, centred in a fixed width per kind of join.
    ControlTextStyle join{};
    std::wstring chordJoin{L"+"};
    float chordJoinWidth{8.0F};
    std::wstring alternativeJoin{L"/"};
    float alternativeJoinWidth{14.0F};
    // A band: its text (the colour unless the band gives one), height, narrowest width and room beside the text.
    // Bands keep these in a large hint too: they are fixed rows, like the key chips. Text wider than the widest plate
    // runs past the band's edges.
    ControlTextStyle band{{}, 13.0F, 700, {0.08F, 0.10F, 0.16F, 1.0F}};
    float bandHeight{22.0F};
    float bandMinimumWidth{80.0F};
    float bandPadding{12.0F};
    // Room inside the plate, between its parts, from the control, from the Canvas's edges; the arrow's size.
    float paddingX{10.0F};
    float paddingY{6.0F};
    float gap{10.0F};
    float offset{8.0F};
    float margin{8.0F};
    float arrowSize{10.0F};
    // Seconds the pointer rests before a hint appears; after a hint hid, the next one within warmSeconds appears
    // after warmDelaySeconds. The game sets them; left at 0 a hint appears at once.
    double delaySeconds{};
    double warmSeconds{};
    double warmDelaySeconds{};
};

// The hints of one Canvas. The Canvas is borrowed and must outlive this; the plate belongs to the overlay layer.
class Tooltip final
{
public:
    Tooltip(Visual2DCanvas& canvas, TooltipStyle style);
    Tooltip(const Tooltip&) = delete;
    Tooltip& operator=(const Tooltip&) = delete;
    ~Tooltip();
    // Lends this object to Borrowed (see BorrowAnchor).
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    // Gives target a hint or replaces it; empty content removes it. A pointed child shows its nearest ancestor's hint.
    // The same content again changes nothing, so a shown plate is not rebuilt.
    void Set(const Visual2DNode& target, TooltipContent content);
    // Hints a line inside a control that keeps the pointer itself (a card's title): it shows while the pointer is
    // over the line and the pointed control holds it.
    void SetLine(const Visual2DNode& line, TooltipContent content);
    // Call after pointer's Process, whose elapsedSeconds is the time a hint waits. pointer: the router of this Canvas.
    // enabled is false while the hinted controls are covered.
    // The control is looked for, and a shown plate laid out, only after pointer hit tested, a hint or enabled changed, a
    // node left the tree or the control found last moved, grew, hid or showed; the plate also when its texts were
    // measured. So a control or line that came under a pointer at rest needs pointer's InvalidateHitTest.
    void Update(const InputState& input, const Visual2DInputRouter& pointer, bool enabled = true);
    void Hide() noexcept;
    // Forgets every hint, for a host that rebuilds its controls.
    void Clear() noexcept;
    [[nodiscard]] bool IsShown() const noexcept;
    // The control whose hint shows; none while hidden.
    [[nodiscard]] std::optional<NodeId> ShownTarget() const noexcept;
    // The plate's bounds in Canvas coordinates while shown.
    [[nodiscard]] std::optional<Rect> PlateBounds() const noexcept;
    [[nodiscard]] std::size_t HintCount() const noexcept;

private:
    // What the target and the plate's place were last found from.
    struct Seen
    {
        std::uint64_t hitTests{};
        std::uint64_t removals{};
        std::uint64_t hints{};
        bool enabled{};

        [[nodiscard]] friend bool operator==(const Seen&, const Seen&) = default;
    };

    // Where a control was when it was found.
    struct Place
    {
        Rect bounds{};
        bool visible{};
    };

    // The node whose hint the pointer is on; null for none.
    [[nodiscard]] const Visual2DNode* ResolveTarget(const Visual2DInputRouter& pointer) const;
    [[nodiscard]] const Visual2DNode* ResolveLine(NodeId hovered, Point pointer) const;
    // Finds the target again when something it depends on changed; returns whether it did.
    [[nodiscard]] bool FollowTarget(const Visual2DInputRouter& pointer, bool enabled);
    [[nodiscard]] static Place PlaceOf(const Visual2DNode& node);
    [[nodiscard]] Visual2DNode* Plate() noexcept;
    void Show();
    // Builds the plate's parts for the content and lays them out beside the target.
    void Build(const TooltipContent& content);
    void Layout();

    // The Canvas this was made for; it must be dropped before the Canvas goes.
    Borrowed<Visual2DCanvas> canvas_;
    TooltipStyle style_;
    std::map<NodeId, TooltipContent> hints_;
    // Hinted lines that take no pointer themselves (SetLine).
    std::set<NodeId> lines_;
    // Counts changes of hints_ and lines_.
    std::uint64_t hintRevision_{};
    // Empty before the first Update.
    std::optional<Seen> seen_;
    // The control or line whose hint the pointer is on, as FollowTarget last found it; null for none. It is read only
    // while no node left the tree since (Seen::removals), as in the overlay layer.
    const Visual2DNode* target_{};
    Place targetPlace_{};
    std::optional<NodeId> armed_;
    std::optional<NodeId> dismissed_;
    std::optional<OverlayId> overlay_;
    // The router's clock in the last Update, when the pointer came to armed_, and how long its hint waits.
    double clock_{};
    double armedAt_{};
    double waitSeconds_{};
    // When a shown hint last hid; empty until one did, so the first hint waits the full delay.
    std::optional<double> hiddenAt_;
    // The shown content's size and side, and the text widths the plate was laid out with.
    float shownWidths_{};
    bool shownLarge_{};
    TooltipSide shownSide_{TooltipSide::Below};
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

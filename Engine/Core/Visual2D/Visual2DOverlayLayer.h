#pragma once

// Content drawn above a Canvas's tree: popups, dialogs and hints. The layer knows no kind of control; whoever
// opens content picks its behavior as an OverlayPolicy value.

#include "Visual2D/Visual2DNode.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>


namespace PhantomCore
{
// Only the order of the tiers: Hint above Popup above Modal. Within a tier, later content is above.
enum class OverlayTier : std::uint8_t
{
    Modal,
    Popup,
    Hint,
};

// What a press outside the content does.
enum class OutsidePress : std::uint8_t
{
    // It reaches what lies below.
    PassesThrough,
    // A full-Canvas scrim takes it; nothing below sees it.
    Blocked,
    // The scrim takes it, closes the content and reports Dismissed from its owner.
    Dismisses,
};

struct OverlayPolicy
{
    OverlayTier tier{OverlayTier::Popup};
    OutsidePress outsidePress{OutsidePress::PassesThrough};
    // A wheel turn outside goes to what lies below and leaves the content open (a menu over the list it belongs to);
    // otherwise the scrim takes it like a press. Only with a scrim (OutsidePress other than PassesThrough).
    bool wheelPassesThrough{};
    // Opening it closes the other content of its tier (reporting Dismissed for each).
    bool exclusiveInTier{};
    // While it is the topmost such content, the keyboard focus stays inside it.
    bool confinesKeyboard{};
};

using OverlayId = std::uint64_t;

// Owned by its Visual2DCanvas, as one child of the Canvas root drawn after (and hit-tested before) the rest of the
// tree. It owns the content it was given; whoever opened it keeps only the OverlayId.
class Visual2DOverlayLayer final
{
public:
    Visual2DOverlayLayer() = default;
    Visual2DOverlayLayer(const Visual2DOverlayLayer&) = delete;
    Visual2DOverlayLayer& operator=(const Visual2DOverlayLayer&) = delete;

    // Opens content, whose bounds are Canvas coordinates (centered, Y-up). owner names the control that opened it:
    // content whose owner leaves the tree closes by itself, and Dismissed reports come from owner. content must
    // take its ids from the Canvas's NodeIdSource.
    OverlayId Open(NodeId owner, std::unique_ptr<Visual2DNode> content, OverlayPolicy policy);
    // False for content already closed.
    bool Close(OverlayId id) noexcept;
    // Closes every open content without Dismissed (a Scene leaving its Canvas).
    void CloseAll() noexcept;
    [[nodiscard]] bool IsOpen(OverlayId id) const noexcept;
    // The content of open id; null once it closed.
    [[nodiscard]] Visual2DNode* Content(OverlayId id) noexcept;
    [[nodiscard]] std::size_t OpenCount() const noexcept;
    // The content node the keyboard focus must stay inside: the topmost open content that confines it.
    [[nodiscard]] std::optional<NodeId> KeyboardScope() const noexcept;
    // Closes the open content that holds node (node is the content or inside it), from a callback of that content;
    // the layer forgets it at once. False when node is in no open content.
    static bool CloseContaining(Visual2DNode& node) noexcept;

private:
    friend class Visual2DCanvas;

    struct Entry
    {
        OverlayId id{};
        NodeId owner{};
        // The entry node (a child of the layer node) holding the scrim and the content.
        NodeId node{};
        NodeId content{};
        OverlayPolicy policy{};
    };

    // Called by the Canvas: makes the layer node under root and keeps the Canvas's actions for Dismissed reports.
    // Both belong to the Canvas, which owns this layer and outlives every call.
    void Attach(Visual2DNode& root, std::vector<Action>& actions, Size logicalSize);
    void Resize(Size logicalSize);
    // Closes content whose owner left the tree, and forgets entries removed from outside (a scrim press).
    void Update();
    [[nodiscard]] Visual2DNode* Layer() const noexcept;
    [[nodiscard]] std::optional<NodeId> LayerId() const noexcept { return layer_; }
    [[nodiscard]] Visual2DNode* EntryNode(const Entry& entry) const noexcept;
    // Removes the entry's node and reports Dismissed from its owner; Forget then drops the entry.
    void Dismiss(Visual2DNode& layer, const Entry& entry);
    void Forget() noexcept;
    void PlaceScrim(Visual2DNode& scrim) const;

    Visual2DNode* root_{}; // The Canvas root, borrowed from the Canvas that owns this layer.
    std::vector<Action>* actions_{}; // The Canvas's actions, borrowed the same way.
    std::optional<NodeId> layer_;
    std::vector<Entry> entries_;
    OverlayId nextId_{1};
    std::uint32_t nextOrder_{};
    Size logicalSize_{};
};

} // namespace PhantomCore

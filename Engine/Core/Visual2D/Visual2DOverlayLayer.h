#pragma once

// Content drawn above a Canvas's tree: popups, dialogs and hints. The layer knows no kind of control; whoever
// opens content picks its behavior as an OverlayPolicy value.

#include "Visual2D/Visual2DNode.h"

#include <cstdint>
#include <functional>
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
    // The layer keeps the content for its owner, which builds it once and keeps pointers into it (a dialog): closing
    // it any way hides it (the content node with it, so its visibility tells whether it is open), Show brings it back
    // above its tier. Remove destroys it, and so does its owner leaving the tree. When the layer closes it for a
    // reason of its own (CloseAll, CloseTier, a press outside that dismisses), the owner reports Dismissed.
    bool kept{};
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

    // Opens content, whose bounds are Canvas coordinates (centered, Y-up). owner names the control that opened it
    // (or the content itself): content whose owner leaves the tree closes by itself, other than kept content also
    // when its owner is hidden, and Dismissed reports come from owner. content must take its ids from the Canvas's
    // NodeIdSource. Returns 0, and content is lost, for null content or while CanOpen is false.
    OverlayId Open(NodeId owner, std::unique_ptr<Visual2DNode> content, OverlayPolicy policy);
    // Whether Open can take content: the layer belongs to a Canvas.
    [[nodiscard]] bool CanOpen() const noexcept;
    // Runs after each Canvas resize while the content exists (a dialog places itself again). The handler belongs to
    // whoever opened the content, which removes the content before the handler's captures end.
    void SetResizeHandler(OverlayId id, std::function<void(Size)> handler);
    // Closes content (kept content hides), and at once the content opened from inside it. False for content
    // already closed.
    bool Close(OverlayId id) noexcept;
    // Shows closed kept content again, above everything of its tier. False for content that is not kept or gone.
    bool Show(OverlayId id) noexcept;
    // Destroys content, kept or not. False for unknown content.
    bool Remove(OverlayId id) noexcept;
    // Closes every open content (a Scene leaving its Canvas): other content goes without Dismissed, kept content
    // hides and its owner reports Dismissed.
    void CloseAll() noexcept;
    // Closes the open content of one tier the same way (an alert closes the open lists, menus and hints).
    void CloseTier(OverlayTier tier) noexcept;
    [[nodiscard]] bool IsOpen(OverlayId id) const noexcept;
    // The content of id: open content, or kept content also while hidden; null once it is gone.
    [[nodiscard]] Visual2DNode* Content(OverlayId id) noexcept;
    [[nodiscard]] std::size_t OpenCount() const noexcept;
    // The content node the keyboard focus must stay inside: the topmost open content that confines it.
    [[nodiscard]] std::optional<NodeId> KeyboardScope() const noexcept;
    // The node inside content that takes the keyboard while the content holds it (a list's search field); the
    // content node itself unless set. target must lie inside the content.
    void SetKeyboardTarget(OverlayId id, NodeId target);
    // The node the keyboard router gives the focus while KeyboardScope holds it: that content's keyboard target.
    [[nodiscard]] std::optional<NodeId> KeyboardTarget() const noexcept;
    // Whether the content that holds the keyboard (KeyboardScope) is of tier: a screen gives its own handlers
    // key-free input while a list or menu (Popup) holds it, but keeps its keys while its dialog (Modal) does.
    [[nodiscard]] bool KeyboardHeldBy(OverlayTier tier) const noexcept;
    // Closes the open content that holds node (node is the content or inside it), from a callback of that content;
    // the layer forgets it at once (kept content hides). False when node is in no open content.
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
        // The owner node, looked up again whenever a node left the tree since (removalsSeen_); null when it is gone.
        const Visual2DNode* ownerNode{};
        std::function<void(Size)> onResize;
        std::optional<NodeId> keyboardTarget;
    };
    [[nodiscard]] const Entry* KeyboardHolder() const noexcept;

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
    // Hides kept content (reporting Dismissed from its owner when report and it was open) and removes other content
    // (the entry is forgotten later, by Forget).
    void Shut(Visual2DNode& layer, const Entry& entry, bool report);
    void Report(const Entry& entry);
    // Closes content whose owner left the tree, and content other than kept whose owner is hidden.
    void CloseOrphans(Visual2DNode& layer);
    void FindOwners() noexcept;
    [[nodiscard]] std::int32_t NextZ(OverlayTier tier) noexcept;
    void Forget() noexcept;
    void PlaceScrim(Visual2DNode& scrim) const;

    Visual2DNode* root_{}; // The Canvas root, borrowed from the Canvas that owns this layer.
    std::vector<Action>* actions_{}; // The Canvas's actions, borrowed the same way.
    std::optional<NodeId> layer_;
    std::vector<Entry> entries_;
    OverlayId nextId_{1};
    std::uint32_t nextOrder_{};
    Size logicalSize_{};
    // The tree's removal count when the entries' owner nodes were last looked up.
    std::optional<std::uint64_t> removalsSeen_;
};

} // namespace PhantomCore

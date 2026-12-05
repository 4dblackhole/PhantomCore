#include "Visual2D/Visual2DOverlayLayer.h"

#include "Visual2D/Visual2DComponents.h"

#include <algorithm>
#include <limits>
#include <utility>


namespace PhantomCore
{
namespace
{
    // The node and every ancestor are visible.
    [[nodiscard]] bool IsShown(const Visual2DNode& node) noexcept
    {
        for (const Visual2DNode* at = &node; at != nullptr; at = at->Parent())
        {
            if (!at->IsVisible())
                return false;
        }
        return true;
    }

    constexpr char LayerName[] = "Visual2D.OverlayLayer";
    constexpr char EntryName[] = "Overlay.Entry";
    // A kept entry's name tells CloseContaining (which has no layer at hand) to hide it rather than remove it.
    constexpr char KeptEntryName[] = "Overlay.KeptEntry";
    constexpr char ScrimName[] = "Overlay.Scrim";
    // Entries of one tier stack in opening order inside the tier's band of z values.
    constexpr std::int32_t TierBand = 100'000'000;

    // Takes every press and wheel turn outside the content; with OutsidePress::Dismisses either closes the entry it
    // belongs to (removing the entry node, which the layer then forgets) and reports Dismissed from the owner.
    class OverlayScrimComponent final : public Visual2DComponent
    {
    public:
        OverlayScrimComponent(const NodeId owner, const bool dismiss, const bool wheelPasses) noexcept
            : opener_(owner), dismiss_(dismiss), wheelPasses_(wheelPasses)
        {
        }

        void OnPointerPress(const PointerEvent& event, std::vector<Action>& actions) override
        {
            Dismiss(event, actions);
        }
        void OnPointerWheel(const PointerEvent& event, std::vector<Action>& actions) override
        {
            if (!wheelPasses_)
                Dismiss(event, actions);
        }
        // Nothing below scrolls under the scrim, unless the policy sends the wheel below.
        [[nodiscard]] bool UsesWheel() const noexcept override
        {
            return !wheelPasses_;
        }
        [[nodiscard]] bool PassesWheel() const noexcept override
        {
            return wheelPasses_;
        }

    private:
        void Dismiss(const PointerEvent& event, std::vector<Action>& actions)
        {
            if (!dismiss_)
                return;
            actions.push_back(Action{opener_, Action::Dismissed{}, event.timestampTicks});
            static_cast<void>(Visual2DOverlayLayer::CloseContaining(Owner()));
        }

        NodeId opener_{};
        bool dismiss_{};
        bool wheelPasses_{};
    };

    // Kept content is open exactly while its entry node and the entry's children (the content, a scrim) are visible.
    void ShowKept(Visual2DNode& entry, const bool open) noexcept
    {
        entry.SetVisible(open);
        for (const auto& child : entry.Children())
            child->SetVisible(open);
    }
}

bool Visual2DOverlayLayer::CloseContaining(Visual2DNode& node) noexcept
{
    for (Visual2DNode* at = &node; at != nullptr; at = at->Parent())
    {
        Visual2DNode* entry = at->Parent();
        Visual2DNode* layer = entry != nullptr ? entry->Parent() : nullptr;
        if (layer == nullptr)
            return false;
        if (entry->Name() == KeptEntryName && layer->Name() == LayerName)
        {
            ShowKept(*entry, false);
            return true;
        }
        if (entry->Name() == EntryName && layer->Name() == LayerName)
            return layer->RemoveChild(entry->Id());
    }
    return false;
}

void Visual2DOverlayLayer::Attach(Visual2DNode& root, std::vector<Action>& actions, const Size logicalSize)
{
    root_ = &root;
    actions_ = &actions;
    logicalSize_ = logicalSize;
    Visual2DNode& layer = root.CreateChild(LayerName);
    layer.SetZIndex(std::numeric_limits<std::int32_t>::max());
    layer_ = layer.Id();
}

bool Visual2DOverlayLayer::CanOpen() const noexcept
{
    return Layer() != nullptr;
}

Visual2DNode* Visual2DOverlayLayer::Layer() const noexcept
{
    if (root_ == nullptr || !layer_.has_value())
        return nullptr;
    for (const auto& child : root_->Children())
    {
        if (child->Id() == *layer_)
            return child.get();
    }
    return nullptr;
}

Visual2DNode* Visual2DOverlayLayer::EntryNode(const Entry& entry) const noexcept
{
    Visual2DNode* layer = Layer();
    if (layer == nullptr)
        return nullptr;
    for (const auto& child : layer->Children())
    {
        if (child->Id() == entry.node)
            return child.get();
    }
    return nullptr;
}

void Visual2DOverlayLayer::PlaceScrim(Visual2DNode& scrim) const
{
    // The entry's origin is the Canvas center, so the scrim spans the whole logical Canvas.
    scrim.SetBounds({-logicalSize_.width * 0.5F, -logicalSize_.height * 0.5F, logicalSize_.width, logicalSize_.height});
}

OverlayId Visual2DOverlayLayer::Open(const NodeId owner, std::unique_ptr<Visual2DNode> content, const OverlayPolicy policy)
{
    Visual2DNode* layer = Layer();
    if (layer == nullptr || content == nullptr)
        return 0;
    Forget();
    if (policy.exclusiveInTier)
    {
        for (const Entry& entry : entries_)
        {
            if (entry.policy.tier == policy.tier)
                Dismiss(*layer, entry);
        }
        Forget();
    }
    Visual2DNode& node = layer->CreateChild(policy.kept ? KeptEntryName : EntryName);
    node.SetZIndex(NextZ(policy.tier));
    if (policy.outsidePress != OutsidePress::PassesThrough)
    {
        Visual2DNode& scrim = node.CreateChild(ScrimName);
        PlaceScrim(scrim);
        scrim.AddComponent<RectangleCollider2DComponent>();
        scrim.AddComponent<OverlayScrimComponent>(owner, policy.outsidePress == OutsidePress::Dismisses,
                                                  policy.wheelPassesThrough);
    }
    Visual2DNode& added = node.AddChild(std::move(content));
    added.SetZIndex(1);
    const OverlayId id = nextId_++;
    entries_.push_back({id, owner, node.Id(), added.Id(), policy, nullptr, {}, std::nullopt});
    removalsSeen_.reset();
    return id;
}

void Visual2DOverlayLayer::SetResizeHandler(const OverlayId id, std::function<void(Size)> handler)
{
    if (const auto found = std::ranges::find(entries_, id, &Entry::id); found != entries_.end())
        found->onResize = std::move(handler);
}

std::int32_t Visual2DOverlayLayer::NextZ(const OverlayTier tier) noexcept
{
    return static_cast<std::int32_t>(tier) * TierBand + static_cast<std::int32_t>(nextOrder_++ % TierBand);
}

void Visual2DOverlayLayer::Shut(Visual2DNode& layer, const Entry& entry, const bool report)
{
    if (!entry.policy.kept)
    {
        static_cast<void>(layer.RemoveChild(entry.node));
        return;
    }
    Visual2DNode* node = EntryNode(entry);
    if (node == nullptr || !node->IsVisible())
        return;
    if (report)
        Report(entry);
    ShowKept(*node, false);
}

void Visual2DOverlayLayer::Report(const Entry& entry)
{
    if (actions_ != nullptr)
        actions_->push_back(Action{entry.owner, Action::Dismissed{}, 0});
}

bool Visual2DOverlayLayer::Close(const OverlayId id) noexcept
{
    Forget();
    const auto found = std::ranges::find(entries_, id, &Entry::id);
    Visual2DNode* layer = Layer();
    if (found == entries_.end() || layer == nullptr)
        return false;
    const bool open = IsOpen(id);
    Shut(*layer, *found, false);
    CloseOrphans(*layer);
    Forget();
    return open;
}

bool Visual2DOverlayLayer::Show(const OverlayId id) noexcept
{
    Forget();
    const auto found = std::ranges::find(entries_, id, &Entry::id);
    Visual2DNode* node = found != entries_.end() ? EntryNode(*found) : nullptr;
    if (node == nullptr || !found->policy.kept)
        return false;
    node->SetZIndex(NextZ(found->policy.tier));
    ShowKept(*node, true);
    return true;
}

bool Visual2DOverlayLayer::Remove(const OverlayId id) noexcept
{
    Forget();
    const auto found = std::ranges::find(entries_, id, &Entry::id);
    if (found == entries_.end())
        return false;
    if (Visual2DNode* layer = Layer())
        static_cast<void>(layer->RemoveChild(found->node));
    entries_.erase(found);
    return true;
}

void Visual2DOverlayLayer::CloseAll() noexcept
{
    if (Visual2DNode* layer = Layer())
    {
        for (const Entry& entry : entries_)
            Shut(*layer, entry, true);
    }
    Forget();
}

void Visual2DOverlayLayer::CloseTier(const OverlayTier tier) noexcept
{
    if (Visual2DNode* layer = Layer())
    {
        for (const Entry& entry : entries_)
        {
            if (entry.policy.tier == tier)
                Shut(*layer, entry, true);
        }
        CloseOrphans(*layer);
    }
    Forget();
}

bool Visual2DOverlayLayer::IsOpen(const OverlayId id) const noexcept
{
    const auto found = std::ranges::find(entries_, id, &Entry::id);
    const Visual2DNode* node = found != entries_.end() ? EntryNode(*found) : nullptr;
    return node != nullptr && node->IsVisible();
}

Visual2DNode* Visual2DOverlayLayer::Content(const OverlayId id) noexcept
{
    const auto found = std::ranges::find(entries_, id, &Entry::id);
    Visual2DNode* entry = found != entries_.end() ? EntryNode(*found) : nullptr;
    if (entry == nullptr)
        return nullptr;
    for (const auto& child : entry->Children())
    {
        if (child->Id() == found->content)
            return child.get();
    }
    return nullptr;
}

std::size_t Visual2DOverlayLayer::OpenCount() const noexcept
{
    return static_cast<std::size_t>(std::ranges::count_if(entries_, [this](const Entry& entry) {
        const Visual2DNode* node = EntryNode(entry);
        return node != nullptr && node->IsVisible();
    }));
}

std::optional<NodeId> Visual2DOverlayLayer::KeyboardScope() const noexcept
{
    const Entry* holder = KeyboardHolder();
    return holder != nullptr ? std::optional<NodeId>{holder->content} : std::nullopt;
}

void Visual2DOverlayLayer::SetKeyboardTarget(const OverlayId id, const NodeId target)
{
    if (const auto found = std::ranges::find(entries_, id, &Entry::id); found != entries_.end())
        found->keyboardTarget = target;
}

std::optional<NodeId> Visual2DOverlayLayer::KeyboardTarget() const noexcept
{
    const Entry* holder = KeyboardHolder();
    if (holder == nullptr)
        return std::nullopt;
    return holder->keyboardTarget.value_or(holder->content);
}

const Visual2DOverlayLayer::Entry* Visual2DOverlayLayer::KeyboardHolder() const noexcept
{
    const Entry* top = nullptr;
    std::int32_t topZ = std::numeric_limits<std::int32_t>::min();
    for (const Entry& entry : entries_)
    {
        const Visual2DNode* node = entry.policy.confinesKeyboard ? EntryNode(entry) : nullptr;
        if (node == nullptr || !node->IsVisible())
            continue;
        if (node->ZIndex() >= topZ)
        {
            top = &entry;
            topZ = node->ZIndex();
        }
    }
    return top;
}

bool Visual2DOverlayLayer::KeyboardHeldBy(const OverlayTier tier) const noexcept
{
    const std::optional<NodeId> scope = KeyboardScope();
    if (!scope.has_value())
        return false;
    const auto holder = std::ranges::find(entries_, *scope, &Entry::content);
    return holder != entries_.end() && holder->policy.tier == tier;
}

void Visual2DOverlayLayer::Resize(const Size logicalSize)
{
    logicalSize_ = logicalSize;
    Visual2DNode* layer = Layer();
    if (layer == nullptr)
        return;
    for (const auto& entry : layer->Children())
    {
        for (const auto& child : entry->Children())
        {
            if (child->Name() == ScrimName)
                PlaceScrim(*child);
        }
    }
    // A handler may open or close content; it runs over a copy of the handlers.
    std::vector<std::function<void(Size)>> handlers;
    for (const Entry& entry : entries_)
    {
        if (entry.onResize)
            handlers.push_back(entry.onResize);
    }
    for (const auto& handler : handlers)
        handler(logicalSize_);
}

void Visual2DOverlayLayer::Update()
{
    if (Visual2DNode* layer = Layer())
        CloseOrphans(*layer);
    Forget();
}

// Owner nodes are looked up only after a node left the tree (or an entry came), not on every frame.
void Visual2DOverlayLayer::FindOwners() noexcept
{
    const std::uint64_t removals = root_->NodeIds().Removals();
    if (removalsSeen_ == removals)
        return;
    removalsSeen_ = removals;
    for (Entry& entry : entries_)
    {
        // Content that is its own owner (a dialog) needs no search: it is there while its entry is.
        entry.ownerNode = entry.owner == entry.content ? nullptr : root_->Find(entry.owner);
    }
}

// A removal may take owners of later entries with it, so the walk starts again (owners looked up anew) after each.
void Visual2DOverlayLayer::CloseOrphans(Visual2DNode& layer)
{
    for (bool removed = true; removed;)
    {
        removed = false;
        Forget();
        FindOwners();
        for (const Entry& entry : entries_)
        {
            if (entry.owner == entry.content)
                continue;
            // Content whose owner is hidden (a list of a drop-down in a closed dialog) closes too; kept content is
            // its own owner's business.
            const bool orphan = entry.ownerNode == nullptr || (!entry.policy.kept && !IsShown(*entry.ownerNode));
            if (orphan && layer.RemoveChild(entry.node))
            {
                removed = true;
                break;
            }
        }
    }
}

void Visual2DOverlayLayer::Dismiss(Visual2DNode& layer, const Entry& entry)
{
    if (!entry.policy.kept)
        Report(entry);
    Shut(layer, entry, true);
}

void Visual2DOverlayLayer::Forget() noexcept
{
    std::erase_if(entries_, [this](const Entry& entry) { return EntryNode(entry) == nullptr; });
}

} // namespace PhantomCore

#include "Visual2D/Visual2DOverlayLayer.h"

#include "Visual2D/Visual2DComponents.h"

#include <algorithm>
#include <limits>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char LayerName[] = "Visual2D.OverlayLayer";
    constexpr char EntryName[] = "Overlay.Entry";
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
}

bool Visual2DOverlayLayer::CloseContaining(Visual2DNode& node) noexcept
{
    for (Visual2DNode* at = &node; at != nullptr; at = at->Parent())
    {
        Visual2DNode* entry = at->Parent();
        Visual2DNode* layer = entry != nullptr ? entry->Parent() : nullptr;
        if (layer == nullptr)
            return false;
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
    Visual2DNode& node = layer->CreateChild(EntryName);
    node.SetZIndex(static_cast<std::int32_t>(policy.tier) * TierBand + static_cast<std::int32_t>(nextOrder_++ % TierBand));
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
    entries_.push_back({id, owner, node.Id(), added.Id(), policy});
    return id;
}

bool Visual2DOverlayLayer::Close(const OverlayId id) noexcept
{
    Forget();
    const auto found = std::ranges::find(entries_, id, &Entry::id);
    if (found == entries_.end())
        return false;
    Visual2DNode* layer = Layer();
    if (layer != nullptr)
        static_cast<void>(layer->RemoveChild(found->node));
    entries_.erase(found);
    return true;
}

void Visual2DOverlayLayer::CloseAll() noexcept
{
    if (Visual2DNode* layer = Layer())
    {
        for (const Entry& entry : entries_)
            static_cast<void>(layer->RemoveChild(entry.node));
    }
    entries_.clear();
}

bool Visual2DOverlayLayer::IsOpen(const OverlayId id) const noexcept
{
    const auto found = std::ranges::find(entries_, id, &Entry::id);
    return found != entries_.end() && EntryNode(*found) != nullptr;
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
    return static_cast<std::size_t>(
        std::ranges::count_if(entries_, [this](const Entry& entry) { return EntryNode(entry) != nullptr; }));
}

std::optional<NodeId> Visual2DOverlayLayer::KeyboardScope() const noexcept
{
    const Entry* top = nullptr;
    std::int32_t topZ = std::numeric_limits<std::int32_t>::min();
    for (const Entry& entry : entries_)
    {
        const Visual2DNode* node = entry.policy.confinesKeyboard ? EntryNode(entry) : nullptr;
        if (node != nullptr && node->ZIndex() >= topZ)
        {
            top = &entry;
            topZ = node->ZIndex();
        }
    }
    return top != nullptr ? std::optional<NodeId>{top->content} : std::nullopt;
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
}

// Removing nodes leaves entries_ alone, so the walk needs no copy; Forget drops the closed entries after it.
void Visual2DOverlayLayer::Update()
{
    Visual2DNode* layer = Layer();
    if (layer == nullptr)
        return;
    for (const Entry& entry : entries_)
    {
        if (root_->Find(entry.owner) == nullptr)
            static_cast<void>(layer->RemoveChild(entry.node));
    }
    Forget();
}

void Visual2DOverlayLayer::Dismiss(Visual2DNode& layer, const Entry& entry)
{
    if (actions_ != nullptr)
        actions_->push_back(Action{entry.owner, Action::Dismissed{}, 0});
    static_cast<void>(layer.RemoveChild(entry.node));
}

void Visual2DOverlayLayer::Forget() noexcept
{
    std::erase_if(entries_, [this](const Entry& entry) { return EntryNode(entry) == nullptr; });
}

} // namespace PhantomCore

#include "Visual2D/Visual2DNode.h"
#include "../../Math/DirectXMathBridge.h"
#include "Text/TextBoundaries.h"
#include "Contract/ContractFailure.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>

namespace PhantomCore
{
using namespace DirectX;


namespace
{
    [[nodiscard]] bool IsFinite(const Point point) noexcept
    {
        return std::isfinite(point.x) && std::isfinite(point.y);
    }

    [[nodiscard]] bool IsValidSize(const Size size) noexcept
    {
        return std::isfinite(size.width) && std::isfinite(size.height) &&
            size.width >= 0.0F && size.height >= 0.0F;
    }

    [[nodiscard]] Rect TransformRect(
        const Rect rect,
        const XMMATRIX& transform) noexcept
    {
        const XMVECTOR corners[] = {
            XMVectorSet(rect.x, rect.y, 0.0F, 1.0F),
            XMVectorSet(rect.x + rect.width, rect.y, 0.0F, 1.0F),
            XMVectorSet(rect.x, rect.y + rect.height, 0.0F, 1.0F),
            XMVectorSet(
                rect.x + rect.width,
                rect.y + rect.height,
                0.0F,
                1.0F)};
        float minimumX = std::numeric_limits<float>::max();
        float minimumY = std::numeric_limits<float>::max();
        float maximumX = std::numeric_limits<float>::lowest();
        float maximumY = std::numeric_limits<float>::lowest();
        for (const XMVECTOR corner : corners)
        {
            const XMVECTOR transformed =
                XMVector3TransformCoord(corner, transform);
            minimumX = std::min(minimumX, XMVectorGetX(transformed));
            minimumY = std::min(minimumY, XMVectorGetY(transformed));
            maximumX = std::max(maximumX, XMVectorGetX(transformed));
            maximumY = std::max(maximumY, XMVectorGetY(transformed));
        }
        return {
            minimumX,
            minimumY,
            maximumX - minimumX,
            maximumY - minimumY};
    }

    [[nodiscard]] std::optional<Rect> IntersectRects(
        const std::optional<Rect>& first,
        const std::optional<Rect>& second) noexcept
    {
        if (!first.has_value())
        {
            return second;
        }
        if (!second.has_value())
        {
            return first;
        }
        const float left = std::max(first->x, second->x);
        const float bottom = std::max(first->y, second->y);
        const float right = std::min(
            first->x + first->width,
            second->x + second->width);
        const float top = std::min(
            first->y + first->height,
            second->y + second->height);
        return Rect{
            left,
            bottom,
            std::max(right - left, 0.0F),
            std::max(top - bottom, 0.0F)};
    }
}

bool Rect::Contains(const Point point) const noexcept
{
    return point.x >= x && point.y >= y &&
        point.x <= x + width && point.y <= y + height;
}

Visual2DNode::RemovalContext::RemovalContext(Visual2DNode& owner) noexcept : root(owner)
{
    root.activeRemovals_ = Borrowed<RemovalContext>(*this);
}

Visual2DNode::RemovalContext::~RemovalContext()
{
    running = false;
    root.activeRemovals_.Reset();
    Visual2DNode::DestroyRetired(*this);
}

Visual2DNode::RemovalScope::RemovalScope(Visual2DNode& root, const bool update)
{
    if (root.activeRemovals_ == nullptr)
    {
        context_ = Borrowed<RemovalContext>(owned_.emplace(root));
        context_->updating = update;
        return;
    }
    if (update && root.activeRemovals_->updating)
        FailContract("A Visual2D tree cannot be updated recursively.");
    context_ = root.activeRemovals_;
    joinedUpdating_ = context_->updating;
    context_->updating = joinedUpdating_ || update;
}

Visual2DNode::RemovalScope::~RemovalScope()
{
    if (!owned_.has_value())
        context_->updating = joinedUpdating_;
}

Visual2DNode::RemovalContext& Visual2DNode::RemovalScope::Context() noexcept
{
    return *context_;
}


Visual2DComponent::~Visual2DComponent() = default;

Visual2DNode& Visual2DComponent::Owner() noexcept
{
    return *owner_;
}

const Visual2DNode& Visual2DComponent::Owner() const noexcept
{
    return *owner_;
}

void Visual2DComponent::Update(const double)
{
}

void Visual2DComponent::AppendDrawPackets(
    std::vector<DrawPacket>&) const
{
}

bool Visual2DComponent::HitTest(const Point) const
{
    return false;
}

void Visual2DComponent::OnPointerEnter(const PointerEvent&, std::vector<Action>&)
{
}

void Visual2DComponent::OnPointerLeave(const PointerEvent&, std::vector<Action>&)
{
}

void Visual2DComponent::OnPointerMove(const PointerEvent&, std::vector<Action>&)
{
}

void Visual2DComponent::OnPointerWheel(const PointerEvent&, std::vector<Action>&)
{
}

void Visual2DComponent::OnPointerPress(const PointerEvent&, std::vector<Action>&)
{
}

void Visual2DComponent::OnPointerRelease(const PointerEvent&, std::vector<Action>&)
{
}

void Visual2DComponent::OnPointerClick(const PointerEvent&, std::vector<Action>&)
{
}

void Visual2DComponent::OnPointerDwell(const PointerEvent&, std::vector<Action>&)
{
}

std::optional<double> Visual2DComponent::DwellSeconds() const noexcept
{
    return std::nullopt;
}

std::optional<double> Visual2DComponent::DwellTime() const noexcept
{
    const std::optional<double> seconds = DwellSeconds();
    // A time that is not a number is reached at once, like one below zero.
    return seconds.has_value() ? std::optional<double>{std::max(0.0, *seconds)} : std::nullopt;
}

void Visual2DComponent::DispatchDwell(const PointerEvent& event, std::vector<Action>& actions)
{
    const auto* dwell = std::get_if<PointerEvent::Dwell>(&event.kind);
    const std::optional<double> time = DwellTime();
    if (dwell != nullptr && time.has_value() && dwell->Reaches(*time))
        OnPointerDwell(event, actions);
}

void Visual2DComponent::OnPressEnded() noexcept
{
}

bool Visual2DComponent::UsesWheel() const noexcept
{
    return false;
}

bool Visual2DComponent::PassesWheel() const noexcept
{
    return false;
}

const TextFont& TextFontSet::For(const std::wstring_view text) const noexcept
{
    for (const TextFontRule& rule : rules)
    {
        for (std::size_t index = 0; index < text.size(); index = NextCodePointBoundary(text, index))
        {
            const char32_t codePoint = CodePointAt(text, index);
            if (codePoint >= rule.first && codePoint <= rule.last)
                return rule.font;
        }
    }
    return base;
}

bool Visual2DComponent::AcceptsKeyboardFocus() const noexcept
{
    return false;
}

bool Visual2DComponent::ComposesText() const noexcept
{
    return false;
}

bool Visual2DComponent::LeavesScreenKeys() const noexcept
{
    return false;
}

void Visual2DComponent::OnKeyboardFocusGained(KeyboardContext&, std::vector<Action>&)
{
}

void Visual2DComponent::OnKeyboardFocusLost(bool, KeyboardContext&, std::vector<Action>&)
{
}

void Visual2DComponent::OnKeyboardTurn(KeyboardContext&, std::vector<Action>&)
{
}

void Visual2DComponent::OnTextInput(const TextInputEvent&, KeyboardContext&, std::vector<Action>&)
{
}

Visual2DNode::Visual2DNode(NodeIdSource& nodeIds, std::string name)
    : nodeIds_(nodeIds),
      id_(nodeIds.Next()),
      name_(std::move(name))
{
}

Visual2DNode::~Visual2DNode()
{
    // The components and children let go of this node (their Borrowed) before its own anchor is checked.
    components_.clear();
    children_.clear();
}

NodeId Visual2DNode::Id() const noexcept
{
    return id_;
}

NodeIdSource& Visual2DNode::NodeIds() noexcept
{
    return *nodeIds_;
}

const std::string& Visual2DNode::Name() const noexcept
{
    return name_;
}

void Visual2DNode::SetName(std::string name)
{
    name_ = std::move(name);
}

TransformNode& Visual2DNode::Transform() noexcept
{
    return transform_;
}

const TransformNode& Visual2DNode::Transform() const noexcept
{
    return transform_;
}

Point Visual2DNode::Position() const noexcept
{
    return position_;
}

void Visual2DNode::SetPosition(const Point position)
{
    if (!IsFinite(position))
    {
        FailContract("Visual2D position must be finite.");
    }
    if (position_.x == position.x && position_.y == position.y)
    {
        return;
    }
    position_ = position;
    UpdateTransformLayout();
}

Size Visual2DNode::NodeSize() const noexcept
{
    return size_;
}

void Visual2DNode::SetSize(const Size size)
{
    if (!IsValidSize(size))
    {
        FailContract(
            "Visual2D node size must be finite and non-negative.");
    }
    if (size_.width == size.width && size_.height == size.height)
    {
        return;
    }
    size_ = size;
    UpdateTransformLayout();
}

Point Visual2DNode::Pivot() const noexcept
{
    return pivot_;
}

void Visual2DNode::SetPivot(const Point normalizedPivot)
{
    if (!IsFinite(normalizedPivot))
    {
        FailContract("Visual2D pivot must be finite.");
    }
    if (pivot_.x == normalizedPivot.x &&
        pivot_.y == normalizedPivot.y)
    {
        return;
    }
    pivot_ = normalizedPivot;
    UpdateTransformLayout();
}

Rect Visual2DNode::Bounds() const noexcept
{
    return {position_.x, position_.y, size_.width, size_.height};
}

void Visual2DNode::SetBounds(const Rect bounds)
{
    if (!IsFinite({bounds.x, bounds.y}) ||
        !IsValidSize({bounds.width, bounds.height}))
    {
        FailContract(
            "Visual2D bounds must be finite and non-negative.");
    }
    const bool samePosition = position_.x == bounds.x && position_.y == bounds.y;
    const bool sameSize = size_.width == bounds.width && size_.height == bounds.height;
    if (samePosition && sameSize)
    {
        return;
    }
    position_ = {bounds.x, bounds.y};
    size_ = {bounds.width, bounds.height};
    UpdateTransformLayout();
}

Rect Visual2DNode::BoundsInCanvas() const
{
    return MapLocalRectToCanvas({0.0F, 0.0F, size_.width, size_.height});
}

Rect Visual2DNode::MapLocalRectToCanvas(const Rect localRect) const
{
    return TransformRect(localRect, NativeMath::LoadFloat4x4(transform_.WorldMatrix()));
}

std::int32_t Visual2DNode::ZIndex() const noexcept
{
    return zIndex_;
}

void Visual2DNode::SetZIndex(const std::int32_t zIndex) noexcept
{
    if (zIndex_ == zIndex)
    {
        return;
    }
    zIndex_ = zIndex;
    if (parent_ != nullptr)
    {
        parent_->InvalidatePaintOrder();
    }
}

bool Visual2DNode::IsVisible() const noexcept
{
    return visible_;
}

void Visual2DNode::SetVisible(const bool visible) noexcept
{
    visible_ = visible;
    if (!visible_)
        EndPresses();
}

bool Visual2DNode::IsEnabled() const noexcept
{
    return enabled_;
}

void Visual2DNode::SetEnabled(const bool enabled) noexcept
{
    enabled_ = enabled;
    if (!enabled_)
        EndPresses();
}

void Visual2DNode::EndPresses() noexcept
{
    hovered_ = false;
    SetPressed(false);
    // By index: a component that hears its press end may add or remove children.
    for (std::size_t index = 0; index < children_.size(); ++index)
        children_[index]->EndPresses();
}

const std::optional<Rect>& Visual2DNode::ClipRect() const noexcept
{
    return clipRect_;
}

void Visual2DNode::SetClipRect(const Rect localRect)
{
    if (!IsFinite({localRect.x, localRect.y}) ||
        !IsValidSize({localRect.width, localRect.height}))
    {
        FailContract(
            "Visual2D clip bounds must be finite and non-negative.");
    }
    clipRect_ = localRect;
}

void Visual2DNode::ClearClipRect() noexcept
{
    clipRect_.reset();
}

bool Visual2DNode::IsHovered() const noexcept
{
    return hovered_;
}

bool Visual2DNode::IsPressed() const noexcept
{
    return pressed_;
}

Visual2DNode* Visual2DNode::Parent() noexcept
{
    return parent_.Get();
}

const Visual2DNode* Visual2DNode::Parent() const noexcept
{
    return parent_.Get();
}

const std::vector<std::unique_ptr<Visual2DNode>>&
Visual2DNode::Children() const noexcept
{
    return children_;
}

Visual2DNode& Visual2DNode::AddChild(
    std::unique_ptr<Visual2DNode> child)
{
    if (child == nullptr || child->parent_ != nullptr)
    {
        FailContract(
            "A Visual2D child must be non-null and unattached.");
    }
    // Ids are unique only within one source, and Find and RemoveChild look children up by id.
    if (child->nodeIds_ != nodeIds_)
    {
        FailContract(
            "A Visual2D child must take its id from its parent's NodeIdSource.");
    }
    child->parent_ = Borrowed<Visual2DNode>(*this);
    child->transform_.SetParent(&transform_);
    Visual2DNode& result = *child;
    children_.push_back(std::move(child));
    InvalidatePaintOrder();
    return result;
}

Visual2DNode& Visual2DNode::CreateChild(std::string name)
{
    return AddChild(std::make_unique<Visual2DNode>(*nodeIds_, std::move(name)));
}

bool Visual2DNode::RemoveChild(const NodeId id) noexcept
{
    const auto iterator = std::ranges::find_if(
        children_, [id](const auto& child) { return child->Id() == id; });
    if (iterator == children_.end())
        return false;

    auto* context = ActiveRemovals();
    nodeIds_->NoteRemoval();
    auto removed = std::move(*iterator);
    removed->transform_.SetParent(nullptr);
    removed->parent_.Reset();
    children_.erase(iterator);
    InvalidatePaintOrder();
    if (context != nullptr)
    {
        removed->retired_ = true;
        removed->activeRemovals_ = Borrowed<RemovalContext>(*context);
        auto* tail = removed.get();
        if (context->nodeTail != nullptr)
            context->nodeTail->retiredNext_ = std::move(removed);
        else
            context->nodes = std::move(removed);
        context->nodeTail = tail;
        ++context->removalRevision;
    }
    return true;
}

Visual2DNode::HitResult Visual2DNode::HitTest(
    const Point canvasPosition,
    const std::optional<Rect>& inheritedClip,
    const Visual2DNode* const skip)
{
    if (!visible_ || !enabled_ || this == skip)
    {
        return {};
    }

    std::optional<Rect> activeClip = inheritedClip;
    if (clipRect_.has_value())
    {
        activeClip = IntersectRects(
            activeClip,
            TransformRect(
                *clipRect_,
                NativeMath::LoadFloat4x4(transform_.WorldMatrix())));
    }
    if (activeClip.has_value() && !activeClip->Contains(canvasPosition))
    {
        return {};
    }

    const std::vector<Visual2DNode*>& paintOrder = PaintOrder();
    for (auto iterator = paintOrder.rbegin();
        iterator != paintOrder.rend(); ++iterator)
    {
        HitResult childHit = (*iterator)->HitTest(
            canvasPosition,
            activeClip,
            skip);
        if (childHit.node)
        {
            return childHit;
        }
    }

    const std::optional<Point> local = MapCanvasPointToLocal(canvasPosition);
    if (!local.has_value())
    {
        return {};
    }
    for (const std::unique_ptr<Visual2DComponent>& component : components_)
    {
        if (component->HitTest(*local))
        {
            return {Borrowed<Visual2DNode>(*this), *local};
        }
    }
    return {};
}

std::optional<Point> Visual2DNode::MapCanvasPointToLocal(
    const Point canvasPosition) const noexcept
{
    XMVECTOR determinant{};
    const XMMATRIX inverse = XMMatrixInverse(
        &determinant,
        NativeMath::LoadFloat4x4(transform_.WorldMatrix()));
    if (std::abs(XMVectorGetX(determinant)) <=
        std::numeric_limits<float>::epsilon())
    {
        return std::nullopt;
    }

    const XMVECTOR origin = XMVector3TransformCoord(
        XMVectorSet(canvasPosition.x, canvasPosition.y, -10000.0F, 1.0F),
        inverse);
    const XMVECTOR direction = XMVector3TransformNormal(
        XMVectorSet(0.0F, 0.0F, 1.0F, 0.0F),
        inverse);
    const float directionZ = XMVectorGetZ(direction);
    if (std::abs(directionZ) <= std::numeric_limits<float>::epsilon())
    {
        return std::nullopt;
    }
    const float parameter = -XMVectorGetZ(origin) / directionZ;
    if (parameter < 0.0F)
    {
        return std::nullopt;
    }
    const XMVECTOR hit = XMVectorMultiplyAdd(
        XMVectorReplicate(parameter), direction, origin);
    const Point localPosition{XMVectorGetX(hit), XMVectorGetY(hit)};
    if (!IsFinite(localPosition))
    {
        return std::nullopt;
    }
    return localPosition;
}

template <typename Node>
Node* Visual2DNode::FindIn(Node& node, const NodeId id) noexcept
{
    if (node.id_ == id)
    {
        return &node;
    }
    for (const std::unique_ptr<Visual2DNode>& child : node.children_)
    {
        if (Node* found = FindIn<Node>(*child, id); found != nullptr)
        {
            return found;
        }
    }
    return nullptr;
}

Visual2DNode* Visual2DNode::Find(const NodeId id) noexcept
{
    return FindIn(*this, id);
}

const Visual2DNode* Visual2DNode::Find(const NodeId id) const noexcept
{
    return FindIn(*this, id);
}

Visual2DNode::RemovalContext* Visual2DNode::ActiveRemovals() noexcept
{
    for (auto* node = this; node != nullptr; node = node->parent_.Get())
    {
        if (node->activeRemovals_)
            return node->activeRemovals_->running ? node->activeRemovals_.Get() : nullptr;
    }
    return nullptr;
}

bool Visual2DNode::HasRetiredAncestor() const noexcept
{
    for (auto* node = this; node != nullptr; node = node->parent_.Get())
    {
        if (node->retired_)
            return true;
    }
    return false;
}

void Visual2DNode::RetireComponent(std::unique_ptr<Visual2DComponent> component) noexcept
{
    if (auto* context = ActiveRemovals())
    {
        auto* tail = component.get();
        if (context->componentTail != nullptr)
            context->componentTail->retiredNext_ = std::move(component);
        else
            context->components = std::move(component);
        context->componentTail = tail;
        ++context->removalRevision;
    }
    // Outside Update and Process, the local owner destroys the removed component now.
}

void Visual2DNode::DestroyRetired(RemovalContext& context) noexcept
{
    // Removed components may inspect their still-live Owner in destruction.
    // Unlink each entry before destruction to avoid a recursive queue teardown.
    while (context.components)
    {
        auto component = std::move(context.components);
        context.components = std::move(component->retiredNext_);
    }
    while (context.nodes)
    {
        auto node = std::move(context.nodes);
        context.nodes = std::move(node->retiredNext_);
    }
}

void Visual2DNode::UpdateRecursive(const double elapsedSeconds)
{
    RemovalScope scope(*this, true);
    UpdateRecursive(elapsedSeconds, scope.Context());
}

void Visual2DNode::UpdateRecursive(
    const double elapsedSeconds, RemovalContext& context)
{
    if (!visible_)
        return;

    // Mark only entries present when this phase starts. Additions before a
    // later node/child phase are eligible there; additions during it wait.
    for (const auto& component : components_)
        component->updatePending_ = true;
    std::size_t index{};
    while (index < components_.size())
    {
        auto* component = components_[index].get();
        if (!component->updatePending_)
        {
            ++index;
            continue;
        }
        component->updatePending_ = false;
        const auto revision = context.removalRevision;
        component->Update(elapsedSeconds);
        if (context.removalRevision != revision && HasRetiredAncestor())
            return;
        // Vector storage/indices may have changed. The object remains alive
        // until the root Update ends, so comparing its address is safe.
        index = index < components_.size() && components_[index].get() == component
            ? index + 1 : 0;
    }

    for (const auto& child : children_)
        child->updatePending_ = true;
    index = 0;
    while (index < children_.size())
    {
        auto* child = children_[index].get();
        if (!child->updatePending_)
        {
            ++index;
            continue;
        }
        child->updatePending_ = false;
        const auto revision = context.removalRevision;
        child->UpdateRecursive(elapsedSeconds, context);
        if (context.removalRevision != revision && HasRetiredAncestor())
            return;
        index = index < children_.size() && children_[index].get() == child
            ? index + 1 : 0;
    }
}

void Visual2DNode::CollectDrawPackets(
    std::vector<DrawPacket>& packets,
    const std::optional<Rect>& inheritedClip) const
{
    if (!visible_)
    {
        return;
    }
    std::optional<Rect> activeClip = inheritedClip;
    if (clipRect_.has_value())
    {
        activeClip = IntersectRects(
            activeClip,
            TransformRect(
                *clipRect_,
                NativeMath::LoadFloat4x4(transform_.WorldMatrix())));
    }
    if (activeClip.has_value() &&
        (activeClip->width <= 0.0F || activeClip->height <= 0.0F))
    {
        return;
    }
    const std::size_t firstPacket = packets.size();
    for (const std::unique_ptr<Visual2DComponent>& component : components_)
    {
        component->AppendDrawPackets(packets);
    }
    const Float4x4 world = transform_.WorldMatrix();
    for (std::size_t index = firstPacket; index < packets.size(); ++index)
    {
        packets[index].nodeTransform = world;
        packets[index].clipBounds = activeClip;
    }

    for (const Visual2DNode* child : PaintOrder())
    {
        child->CollectDrawPackets(packets, activeClip);
    }
}

void Visual2DNode::DispatchPointerEvent(
    const PointerCallback callback,
    const PointerEvent& event,
    std::vector<Action>& actions,
    const RemovalContext& context)
{
    // Like Update: a handler may add or remove components, so visit by index the components marked when
    // dispatch starts, and stop once a handler has removed this node or an ancestor.
    for (const auto& component : components_)
        component->pointerPending_ = true;
    std::size_t index{};
    while (index < components_.size())
    {
        auto* component = components_[index].get();
        if (!component->pointerPending_)
        {
            ++index;
            continue;
        }
        component->pointerPending_ = false;
        const auto revision = context.removalRevision;
        (component->*callback)(event, actions);
        if (context.removalRevision != revision && HasRetiredAncestor())
            return;
        index = index < components_.size() && components_[index].get() == component
            ? index + 1 : 0;
    }
}

void Visual2DNode::InvalidatePaintOrder() noexcept
{
    paintOrder_.Invalidate();
}

const std::vector<Visual2DNode*>& Visual2DNode::PaintOrder() const
{
    return paintOrder_.Get(
        [this](std::vector<Visual2DNode*>& order)
        {
            order.clear();
            order.reserve(children_.size());
            for (const std::unique_ptr<Visual2DNode>& child : children_)
            {
                order.push_back(child.get());
            }
            std::stable_sort(
                order.begin(),
                order.end(),
                [](const Visual2DNode* left, const Visual2DNode* right)
                {
                    return left->zIndex_ < right->zIndex_;
                });
        });
}

void Visual2DNode::SetHovered(const bool hovered) noexcept
{
    hovered_ = hovered;
}

// The one place a press ends, so every component that holds a drag hears it the same way.
void Visual2DNode::SetPressed(const bool pressed) noexcept
{
    const bool ended = pressed_ && !pressed;
    pressed_ = pressed;
    if (!ended)
        return;
    for (const auto& component : components_)
        component->OnPressEnded();
}

void Visual2DNode::UpdateTransformLayout() noexcept
{
    transform_.SetPivot(
        size_.width * pivot_.x,
        size_.height * pivot_.y,
        0.0F);
    transform_.SetPosition(
        position_.x - size_.width * pivot_.x,
        position_.y - size_.height * pivot_.y,
        transform_.Position().z);
}

} // namespace PhantomCore

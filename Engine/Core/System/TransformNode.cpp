#include "System/TransformNode.h"
#include "../../Math/DirectXMathBridge.h"
#include "Contract/ContractFailure.h"

#include <algorithm>

namespace PhantomCore
{
using namespace DirectX;


namespace
{
    [[nodiscard]] bool Equal(
        const Float3& value,
        const float x,
        const float y,
        const float z) noexcept
    {
        return value.x == x && value.y == y && value.z == z;
    }

    [[nodiscard]] bool Equal(
        const Float4& left,
        const Float4& right) noexcept
    {
        return left.x == right.x && left.y == right.y &&
            left.z == right.z && left.w == right.w;
    }
}

TransformNode::~TransformNode()
{
    SetParent(nullptr);
    for (TransformNode* child : children_)
    {
        child->parent_.Reset();
        child->MarkWorldDirty();
    }
}

void TransformNode::SetPosition(
    const float x,
    const float y,
    const float z) noexcept
{
    if (Equal(position_, x, y, z))
    {
        return;
    }
    position_ = {x, y, z};
    MarkWorldDirty();
}

void TransformNode::SetScale(
    const float x,
    const float y,
    const float z) noexcept
{
    if (Equal(scale_, x, y, z))
    {
        return;
    }
    scale_ = {x, y, z};
    MarkWorldDirty();
}

void TransformNode::SetPivot(
    const float x,
    const float y,
    const float z) noexcept
{
    if (Equal(pivot_, x, y, z))
    {
        return;
    }
    pivot_ = {x, y, z};
    MarkWorldDirty();
}

void TransformNode::SetRotationRollPitchYaw(
    const float pitch,
    const float yaw,
    const float roll) noexcept
{
    const Float4 rotation = NativeMath::StoreFloat4(XMQuaternionRotationRollPitchYaw(pitch, yaw, roll));
    if (Equal(rotation_, rotation))
    {
        return;
    }
    rotation_ = rotation;
    MarkWorldDirty();
}

void TransformNode::SetRotationQuaternion(
    const float x,
    const float y,
    const float z,
    const float w) noexcept
{
    const Float4 rotation = NativeMath::StoreFloat4(XMQuaternionNormalize(XMVectorSet(x, y, z, w)));
    if (Equal(rotation_, rotation))
    {
        return;
    }
    rotation_ = rotation;
    MarkWorldDirty();
}

const Float3& TransformNode::Position() const noexcept
{
    return position_;
}

const Float3& TransformNode::Scale() const noexcept
{
    return scale_;
}

const Float3& TransformNode::Pivot() const noexcept
{
    return pivot_;
}

const Float4& TransformNode::Rotation() const noexcept
{
    return rotation_;
}

void TransformNode::SetParent(TransformNode* parent)
{
    if (parent_ == parent)
    {
        return;
    }

    for (TransformNode* ancestor = parent;
        ancestor != nullptr;
        ancestor = ancestor->parent_.Get())
    {
        if (ancestor == this)
        {
            FailContract(
                "A transform hierarchy cannot contain a cycle.");
        }
    }

    if (parent_ != nullptr)
    {
        std::erase(parent_->children_, this);
    }
    parent_ = Borrowed<TransformNode>(parent);
    if (parent_ != nullptr)
    {
        parent_->children_.push_back(this);
    }
    MarkWorldDirty();
}

TransformNode* TransformNode::Parent() noexcept
{
    return parent_.Get();
}

const TransformNode* TransformNode::Parent() const noexcept
{
    return parent_.Get();
}

std::span<TransformNode* const> TransformNode::Children() noexcept
{
    return children_;
}

std::span<const TransformNode* const> TransformNode::Children() const noexcept
{
    return children_;
}

const Float4x4& TransformNode::WorldMatrix() const
{
    return world_.Get(
        [this](Float4x4& world)
        {
            const XMMATRIX local =
                XMMatrixTranslation(-pivot_.x, -pivot_.y, -pivot_.z) *
                XMMatrixScaling(scale_.x, scale_.y, scale_.z) *
                XMMatrixRotationQuaternion(NativeMath::LoadFloat4(rotation_)) *
                XMMatrixTranslation(
                    position_.x + pivot_.x,
                    position_.y + pivot_.y,
                    position_.z + pivot_.z);
            world = NativeMath::StoreFloat4x4(
                parent_ != nullptr ? local * NativeMath::LoadFloat4x4(parent_->WorldMatrix()) : local);
        });
}

void TransformNode::UpdateWorldRecursive() const
{
    static_cast<void>(WorldMatrix());
    for (const TransformNode* child : children_)
    {
        child->UpdateWorldRecursive();
    }
}

void TransformNode::MarkWorldDirty() noexcept
{
    // A parent transform affects every descendant world matrix, so defer
    // recomputation until WorldMatrix()/UpdateWorldRecursive is requested.
    if (world_.IsStale())
    {
        return;
    }
    world_.Invalidate();
    for (TransformNode* child : children_)
    {
        child->MarkWorldDirty();
    }
}

} // namespace PhantomCore

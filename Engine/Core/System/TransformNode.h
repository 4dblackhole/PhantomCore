#pragma once

// System feature: reusable hierarchical local and world transforms.

#include "System/Borrowed.h"
#include "System/LazyValue.h"

#include "../../Math/Math.h"

#include <span>
#include <vector>


// Public hierarchical local/world transform used by Client scene objects.
namespace PhantomCore
{
class TransformNode final
{
public:
    TransformNode() = default;
    ~TransformNode();

    TransformNode(const TransformNode&) = delete;
    TransformNode& operator=(const TransformNode&) = delete;

    void SetPosition(float x, float y, float z) noexcept;
    void SetScale(float x, float y, float z) noexcept;
    // Pivot is expressed in the node's local units. Position continues to
    // identify the unrotated local origin, so existing 3D users keep the
    // same behavior while 2D nodes can rotate around any point.
    void SetPivot(float x, float y, float z) noexcept;
    void SetRotationRollPitchYaw(
        float pitch,
        float yaw,
        float roll) noexcept;
    void SetRotationQuaternion(
        float x,
        float y,
        float z,
        float w) noexcept;

    [[nodiscard]] const Float3& Position() const noexcept;
    [[nodiscard]] const Float3& Scale() const noexcept;
    [[nodiscard]] const Float3& Pivot() const noexcept;
    [[nodiscard]] const Float4& Rotation() const noexcept;

    // Transform links never own either endpoint. The object/scene tree is
    // the single lifetime owner and must outlive its TransformNode links.
    void SetParent(TransformNode* parent);
    // A const node lends its links read-only; changing a linked node needs a non-const one.
    [[nodiscard]] TransformNode* Parent() noexcept;
    [[nodiscard]] const TransformNode* Parent() const noexcept;
    [[nodiscard]] std::span<TransformNode* const> Children() noexcept;
    [[nodiscard]] std::span<const TransformNode* const> Children() const noexcept;

    // Lends this object to Borrowed (see BorrowAnchor): a child borrows its parent.
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept
    {
        return borrows_;
    }

    [[nodiscard]] const Float4x4& WorldMatrix() const;
    // Fills the cached world matrices of this subtree; the transforms themselves do not change.
    void UpdateWorldRecursive() const;
    // How many times the world matrix of this node was made: setters only mark it stale and a read makes it once.
    [[nodiscard]] std::size_t WorldBuilds() const noexcept
    {
        return world_.Made();
    }

private:
    void MarkWorldDirty() noexcept;

    Float3 position_{0.0F, 0.0F, 0.0F};
    Float3 scale_{1.0F, 1.0F, 1.0F};
    Float3 pivot_{};
    Float4 rotation_{0.0F, 0.0F, 0.0F, 1.0F};
    LazyValue<Float4x4> world_;
    // Not owned: the link is two-way and neither end owns the other (see SetParent); a destroyed node unlinks itself,
    // so no Borrowed outlives the parent.
    Borrowed<TransformNode> parent_;
    std::vector<TransformNode*> children_;
    // Last member, so it is checked first when this object goes: no Borrowed may still point at it.
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore

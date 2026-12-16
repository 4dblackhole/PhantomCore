#pragma once

#include "Query/Collision.h"
#include "Shape/Shape.h"
#include "Shape/Vertex.h"
#include "Texture/TextureManager.h"

#include "../../Math/Math.h"
#include "System/Borrowed.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <limits>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>


namespace PhantomCore
{
enum class MeshVertexLayout : std::uint8_t
{
    Unsupported,
    Position,
    PositionUv,
    PositionColor,
    PositionUvColor,
    PositionNormal,
    PositionNormalUv,
    PositionNormalUvColor,
};

template <typename VertexType>
inline constexpr MeshVertexLayout MeshVertexLayoutFor =
    MeshVertexLayout::Unsupported;

template <>
inline constexpr MeshVertexLayout
    MeshVertexLayoutFor<VertexPosition> =
        MeshVertexLayout::Position;
template <>
inline constexpr MeshVertexLayout
    MeshVertexLayoutFor<VertexPositionUv> =
        MeshVertexLayout::PositionUv;
template <>
inline constexpr MeshVertexLayout
    MeshVertexLayoutFor<VertexPositionColor> =
        MeshVertexLayout::PositionColor;
template <>
inline constexpr MeshVertexLayout
    MeshVertexLayoutFor<VertexPositionUvColor> =
        MeshVertexLayout::PositionUvColor;
template <>
inline constexpr MeshVertexLayout
    MeshVertexLayoutFor<VertexPositionNormal> =
        MeshVertexLayout::PositionNormal;
template <>
inline constexpr MeshVertexLayout
    MeshVertexLayoutFor<VertexPositionNormalUv> =
        MeshVertexLayout::PositionNormalUv;
template <>
inline constexpr MeshVertexLayout
    MeshVertexLayoutFor<VertexPositionNormalUvColor> =
        MeshVertexLayout::PositionNormalUvColor;

class MeshRenderSystem;

// Only MeshRenderSystem can make one, so only it constructs the GPU mesh and material objects below. Their
// constructors take it publicly because std::make_shared calls them.
class MeshResourceKey final
{
    friend class MeshRenderSystem;
    MeshResourceKey() = default;
};

// Immutable GPU copy of one Shape.  Geometry remains CPU/backend-neutral;
// this object exclusively owns the D3D12 vertex and index resources.
class GpuMesh final
{
public:
    explicit GpuMesh(MeshResourceKey);
    ~GpuMesh();

    GpuMesh(const GpuMesh&) = delete;
    GpuMesh& operator=(const GpuMesh&) = delete;

    [[nodiscard]] MeshVertexLayout VertexLayout() const noexcept;
    [[nodiscard]] std::uint32_t IndexCount() const noexcept;
    [[nodiscard]] const Sphere3D&
        LocalBoundingSphere() const noexcept;

private:
    friend class MeshRenderSystem;

    struct Impl;
    std::unique_ptr<Impl> implementation_;
    MeshVertexLayout vertexLayout_{MeshVertexLayout::Unsupported};
    std::uint32_t indexCount_{};
    Sphere3D localBoundingSphere_{};
};

// Shared: many MeshInstances (and Visual2D's image quad) draw one mesh, and each
// frame that drew it keeps it until its fence.
using GpuMeshHandle = std::shared_ptr<const GpuMesh>;

enum class BuiltInMaterial : std::uint8_t
{
    UnlitVertexColor,
    UnlitVertexColorTextureArray,
    UnlitVertexColorTextureArrayAlphaBlend,
};

// Shared shader/root-signature/PSO definition.  Instances refer to this
// immutable template so expensive pipeline objects are created once.
class MaterialTemplate final
{
public:
    explicit MaterialTemplate(MeshResourceKey);
    ~MaterialTemplate();

    MaterialTemplate(const MaterialTemplate&) = delete;
    MaterialTemplate& operator=(const MaterialTemplate&) = delete;

    [[nodiscard]] BuiltInMaterial Type() const noexcept;
    [[nodiscard]] MeshVertexLayout RequiredVertexLayout() const noexcept;

private:
    friend class MaterialInstance;
    friend class MeshRenderSystem;

    BuiltInMaterial type_{BuiltInMaterial::UnlitVertexColor};
    MeshVertexLayout requiredVertexLayout_{
        MeshVertexLayout::PositionColor};
    bool usesTextureSet_{};
    bool alphaBlended_{};
    struct Impl;
    std::unique_ptr<Impl> implementation_;
};

using MaterialTemplateHandle = std::shared_ptr<const MaterialTemplate>;

// Per-material binding object.  A textured instance retains its
// TextureSet, and every submitted frame retains the set it drew with
// until its fence, so SetTextureSet may replace the set at any time.
class MaterialInstance final
{
public:
    MaterialInstance(MeshResourceKey, MaterialTemplateHandle materialTemplate);
    MaterialInstance(const MaterialInstance&) = delete;
    MaterialInstance& operator=(const MaterialInstance&) = delete;

    [[nodiscard]] const MaterialTemplateHandle& Template() const noexcept;
    void SetTextureSet(TextureSetHandle textureSet);
    [[nodiscard]] const TextureSetHandle& Textures() const noexcept;

private:
    friend class MeshRenderSystem;

    MaterialTemplateHandle materialTemplate_;
    TextureSetHandle textureSet_;
};

// Shared: MeshInstances that use one material (and Visual2D's world planes) hold
// it, and each frame that drew it keeps it until its fence.
using MaterialInstanceHandle = std::shared_ptr<MaterialInstance>;

// The corners of a mesh cut round: the rectangle in mesh coordinates and their radius there.
struct MeshRounding final
{
    Float4 rectLocal{};
    float radiusLocal{};
};

// One mesh to draw.
struct MeshSubmission final
{
    GpuMeshHandle mesh;
    MaterialInstanceHandle material;
    Float4x4 world{};
    Float4x4 viewProjection{};
    Float4 color{1.0F, 1.0F, 1.0F, 1.0F};
    Float2 uvScale{1.0F, 1.0F};
    Float2 uvOffset{};
    // A texture of a textured material's set; empty draws untextured.
    std::optional<std::uint32_t> textureIndex;
    // Pixel-space {left, top, right, bottom}; empty draws unclipped.
    std::optional<Float4> clipRectPixels;
    std::optional<MeshRounding> rounding;
};

// Owns common material pipelines, uploads Shape data, batches submitted
// mesh instances, and records DrawIndexedInstanced calls.
class MeshRenderSystem final
{
public:
    MeshRenderSystem();
    ~MeshRenderSystem();

    MeshRenderSystem(const MeshRenderSystem&) = delete;
    MeshRenderSystem& operator=(const MeshRenderSystem&) = delete;

    template <ShapeVertex VertexType>
    [[nodiscard]] GpuMeshHandle CreateMesh(
        const Shape& shape)
    {
        constexpr MeshVertexLayout layout =
            MeshVertexLayoutFor<std::remove_cv_t<VertexType>>;
        static_assert(
            layout != MeshVertexLayout::Unsupported,
            "Register this vertex type with MeshVertexLayoutFor before "
            "uploading it.");

        const std::vector<VertexType> vertices =
            shape.CreateVertices<VertexType>();
        const std::span<const VertexType> vertexSpan{
            vertices.data(),
            vertices.size()};
        return CreateMeshData(
            std::as_bytes(vertexSpan),
            sizeof(VertexType),
            layout,
            shape.Indices(),
            ComputeLocalBoundingSphere(shape));
    }

    [[nodiscard]] MaterialInstanceHandle CreateMaterial(
        BuiltInMaterial material);
    [[nodiscard]] TextureManager& Textures() noexcept;
    [[nodiscard]] const TextureManager& Textures() const noexcept;

    // Stores CPU-side instance data only. The engine batches equal
    // mesh/material pairs when it records the frame.
    void Submit(MeshSubmission submission);

    // Visual2D's renderer borrows the mesh system for its images and their textures.
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept { return borrows_; }

private:
    friend struct MeshRenderingBackend;
    struct Impl;
    std::unique_ptr<Impl> implementation_;
    [[msvc::no_unique_address]] BorrowAnchor borrows_;

    [[nodiscard]] GpuMeshHandle CreateMeshData(
        std::span<const std::byte> vertexBytes,
        std::size_t vertexStrideBytes,
        MeshVertexLayout layout,
        std::span<const std::uint32_t> indices,
        const Sphere3D& localBoundingSphere);
    [[nodiscard]] static Sphere3D ComputeLocalBoundingSphere(
        const Shape& shape) noexcept;
};

} // namespace PhantomCore

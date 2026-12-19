#pragma once

// System feature: backend-neutral view and projection matrices.

#include "Query/Collision.h"
#include "System/LazyValue.h"

#include "../../Math/Math.h"

#include <cstdint>


namespace PhantomCore
{
enum class CameraProjectionType : std::uint8_t
{
    Perspective,
    Orthographic,
};

// Backend-neutral, left-handed camera state for 3D and 2D scenes.
// Position/yaw/pitch produce the view matrix.  Select Perspective for a
// FOV-based 3D camera or Orthographic for a 2D-style size-based camera.
class Camera final
{
public:
    Camera() = default;

    void SetPosition(float x, float y, float z) noexcept;
    void SetPosition(const Float3& position) noexcept;
    [[nodiscard]] const Float3& Position() const noexcept;

    // Angles are radians.  Pitch is clamped short of +/- pi/2 so the
    // forward vector never becomes parallel to the world-up vector.
    void SetYawPitchRadians(float yawRadians, float pitchRadians) noexcept;
    void AddYawPitchRadians(
        float yawDeltaRadians,
        float pitchDeltaRadians) noexcept;
    [[nodiscard]] float YawRadians() const noexcept;
    [[nodiscard]] float PitchRadians() const noexcept;

    [[nodiscard]] Float3 Forward() const noexcept;
    [[nodiscard]] Float3 Right() const noexcept;
    [[nodiscard]] Float3 Up() const noexcept;

    // Perspective arguments are vertical FOV in radians, aspect ratio,
    // and positive near/far planes.  This also selects Perspective mode.
    void SetPerspective(
        float verticalFieldOfViewRadians,
        float aspectRatio,
        float nearPlane,
        float farPlane);
    void SetVerticalFieldOfViewRadians(float fieldOfViewRadians);
    void SetPerspectiveAspectRatio(float aspectRatio);

    // Orthographic width/height define the visible world size.  It is
    // suitable for 2D rendering; use SetOrthographicSize on resize when
    // the logical 2D viewport should follow the window dimensions.
    void SetOrthographic(
        float width,
        float height,
        float nearPlane,
        float farPlane);
    void SetOrthographicSize(float width, float height);
    void SetDepthRange(float nearPlane, float farPlane);

    [[nodiscard]] CameraProjectionType ProjectionType() const noexcept;
    [[nodiscard]] float VerticalFieldOfViewRadians() const noexcept;
    [[nodiscard]] float PerspectiveAspectRatio() const noexcept;
    [[nodiscard]] float OrthographicWidth() const noexcept;
    [[nodiscard]] float OrthographicHeight() const noexcept;
    [[nodiscard]] float NearPlane() const noexcept;
    [[nodiscard]] float FarPlane() const noexcept;

    [[nodiscard]] Float4x4 ViewMatrix() const noexcept;
    [[nodiscard]] Float4x4 ProjectionMatrix() const noexcept;
    [[nodiscard]] Float4x4 ViewProjectionMatrix() const noexcept;
    [[nodiscard]] const ViewFrustum& Frustum() const noexcept;
    // How many times the view matrix and the projection matrix were made: setters only mark them stale and a read makes
    // each once.
    [[nodiscard]] std::size_t ViewBuilds() const noexcept
    {
        return view_.Made();
    }
    [[nodiscard]] std::size_t ProjectionBuilds() const noexcept
    {
        return projection_.Made();
    }

private:
    [[nodiscard]] static float ClampPitch(float pitchRadians) noexcept;
    void MarkViewDirty() noexcept;
    void MarkProjectionDirty() noexcept;
    [[nodiscard]] const Float4x4& View() const noexcept;
    [[nodiscard]] const Float4x4& Projection() const noexcept;
    [[nodiscard]] const Float4x4& ViewProjection() const noexcept;

    Float3 position_{};
    float yawRadians_{};
    float pitchRadians_{};
    CameraProjectionType projectionType_{CameraProjectionType::Perspective};
    float verticalFieldOfViewRadians_{Pi / 3.0F};
    float perspectiveAspectRatio_{1.0F};
    float orthographicWidth_{1.0F};
    float orthographicHeight_{1.0F};
    float nearPlane_{0.1F};
    float farPlane_{1000.0F};
    LazyValue<Float4x4> view_;
    LazyValue<Float4x4> projection_;
    LazyValue<Float4x4> viewProjection_;
    LazyValue<ViewFrustum> frustum_;
};

} // namespace PhantomCore

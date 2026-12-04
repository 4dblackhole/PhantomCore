# 충돌 연산

렌더링·Scene·D3D12와 무관한 stateless 충돌 판정이다(`Engine/Collision/Query/Collision.h`).
Client는 `PhantomCore.h`만 include한다.

## 지원 타입

### 2D

- 타입: `Line2D`(무한 직선), `LineSegment2D`(선분), `Circle2D`, `Obb2D`(중심, 로컬 반크기, 반시계 방향 회전각).
- 판정: 원–직선, 원–선분, 원–OBB, OBB–OBB(`Intersects`), 점에서 선분·OBB까지 가장 가까운 점(`ClosestPoint`).

### 3D

- 타입: `Line3D`(무한 직선), `Ray3D`(반직선), `LineSegment3D`, `Plane3D`(`dot(normal, point) = distanceFromOrigin`),
  `Sphere3D`, `Triangle3D`, `Obb3D`(중심, 로컬 반크기, `(x, y, z, w)` quaternion), `ViewFrustum`(안쪽을 향하는 여섯 평면).
- 판정(`Intersects`): 평면–직선·ray·선분, 삼각형–ray, 구–직선·ray·선분, 구–OBB, OBB–OBB.
- 교점(`Intersect`): 평면은 `LineHit3D`, 삼각형–ray는 `TriangleHit3D`(barycentric 포함. 뒷면을 버릴지는 호출자가 정한다).
- `Classify(ViewFrustum, Sphere3D)`는 `VolumeIntersection::Outside`/`Intersecting`/`Inside`를 돌려준다.
- `Plane3D`의 normal과 `Obb3D`의 quaternion은 정규화하지 않아도 된다.

## 직선과 선분의 차이

```cpp
PhantomCore::Circle2D note{{100.0F, 80.0F}, 16.0F};
// 화면 전체를 가로지르는 직선
const bool touchesLine = PhantomCore::Intersects(note, PhantomCore::Line2D{{0.0F, 64.0F}, {1.0F, 0.0F}});
// 두 끝점 사이만
const bool touchesSegment =
    PhantomCore::Intersects(note, PhantomCore::LineSegment2D{{20.0F, 64.0F}, {180.0F, 64.0F}});
```

- 방향 벡터의 길이는 1이 아니어도 된다. 방향이 0인 직선·ray는 충돌하지 않는다.
- 시작점과 끝점이 같은 선분은 점 하나로 판정한다.

## 평면 교점

```cpp
if (const auto hit = PhantomCore::Intersect(ground, mouseRay))
{
    const PhantomCore::Float3 point = hit->point;
    const float rayParameter = hit->parameter; // origin + direction * parameter
}
```

- 선분의 `parameter`는 `[0, 1]`이다.
- 직선·ray·선분이 평면 위에 놓이면 시작점을 대표 교점으로 돌려주고 `parameter`는 0이다.
- 평면과 평행하고 떨어져 있으면 `std::nullopt`다.

## OBB 판정

`Intersects(Obb2D, Obb2D)`, `Intersects(Sphere3D, Obb3D)`, `Intersects(Obb3D, Obb3D)`를 쓴다.
3D OBB는 내부에서 DirectXCollision을 쓰지만 그 타입은 공개 API에 나오지 않는다.

## Camera 절두체와 Bounding Sphere

```cpp
const std::optional<PhantomCore::Sphere3D> worldBounds =
    PhantomCore::TransformSphere(localBounds, transform.WorldMatrix());
const bool visible = worldBounds.has_value() &&
    PhantomCore::Classify(camera.Frustum(), *worldBounds) != PhantomCore::VolumeIntersection::Outside;
```

- `MakeViewFrustum`은 left-handed row-vector ViewProjection 행렬에서 여섯 평면을 뽑는다.
- `TransformSphere`는 비균일 scale이나 shear가 있어도 반지름을 과소평가하지 않는다.
  Sphere나 행렬이 유한하지 않으면 빈 `std::optional`이고, `MeshInstance`는 그런 인스턴스를 그리지 않는다.
- `MeshInstance::Submit`은 `Outside`이면 제출하지 않는다. 로컬 Sphere는 `GpuMesh`를 만들 때 한 번 계산한다.
- 화면 Canvas와 2D clip은 이 절두체 경로를 쓰지 않는다.

## 경계와 잘못된 입력

- 접하기만 해도 충돌이다.
- 기본 허용 오차는 `DefaultEpsilon`이다. 각 함수의 마지막 인자로 다른 값을 줄 수 있다.
- 음수 반지름, 음수 half extent, 길이 0인 plane normal·quaternion은 충돌 없음이다.
- 판정 함수는 예외를 던지지 않는다.

## 테스트

`PhantomCore.Cpu.Tests`와 `PhantomCore.Collision.Tests`의 기본 실행이 같은 검사(`Tests/Collision/CollisionTests.cpp`)를 돌린다.

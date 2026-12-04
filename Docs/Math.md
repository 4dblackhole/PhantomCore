# 엔진 수학 값과 변환

공개 SDK의 수학 타입은 `PhantomCore::Float2`, `Float3`, `Float4`, `Float4x4`다(`Engine/Math/Math.h`).
공개 타입은 DirectX에 의존하지 않는다.

- 표준 레이아웃이고 trivially copyable한 float 값이다. 크기는 8/12/16/64바이트이고 SIMD 정렬을 요구하지 않는다.
- 벡터 성분은 `x`/`y`/`z`/`w`, 행렬 원소는 `m[행][열]`이다.
- 행렬은 행 우선 저장, 행 벡터 곱이다. `Multiply(a, b)`는 a를 적용한 뒤 b를 적용한다.
- 좌표계는 왼손이다. `Camera`의 행렬도 `Float4x4`다. 각도는 라디안이다(`Pi`, `HalfPi`, `QuarterPi`).
- 함수: `IdentityMatrix`, `TranslationMatrix`, `ScalingMatrix`, `RotationYMatrix`, `OrthographicLHMatrix`, `Multiply`,
  `Inverse`, `TransformPoint`, `TransformDirection`.
- `TransformPoint`는 동차 나눗셈을 한다. `TransformDirection`은 평행 이동을 적용하지 않는다.
- `Inverse`는 특이 행렬이면 IEEE 부동소수점 결과를 돌려준다. 가역성은 호출자가 확인한다.
- Geometry와 Collision은 이 타입만 참조하고 Core에 의존하지 않는다.
- `DirectXMathBridge.h`와 SIMD 연산은 엔진 구현 안에서만 쓴다. 변환은 값 복사로 한다.

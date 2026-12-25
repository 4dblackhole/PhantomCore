# PhantomCore 프로젝트 구조

엔진 소스, 엔진 테스트, 문서만 있는 저장소다. 기능과 의존 방향은 [EngineOverview](EngineOverview.md)에 있다.

```text
PhantomCore/
├─ Engine/
│  ├─ Platform.Win32/      창, Raw Input, 글자·IME 입력, 실행 경로, 크래시 덤프
│  ├─ Audio/               backend-neutral API, FMOD backend, PhantomAudio backend, PCM 디코딩, 속도 변환
│  ├─ Collision/           충돌 질의
│  ├─ Geometry/            정점 형식, Shape, primitive
│  ├─ Math/                공개 수학 값(PhantomCore.Engine 프로젝트가 빌드)
│  ├─ Graphics.D3D12/      renderer, mesh, texture, text, shader, Visual2D 그리기
│  ├─ Core/                loop, Client 계약, 진단, Scene, System, Visual2D
│  └─ SDK/                 통합 PhantomCore.lib와 생성 PhantomCore.h
├─ Tests/                  Cpu.Tests, Collision.Tests, StressClient
├─ Scripts/Verify/         스타일 검사, 병합 전 검증, 공유 검증 잠금
├─ Docs/
└─ PhantomCore.sln
```

- 기능 프로젝트는 원본 파일의 소유 경계다. 소비자는 `Engine/SDK/PhantomCore.vcxproj` 하나만 참조한다.
- 모든 엔진 원본 파일(내부 헤더 포함)은 자기 기능 프로젝트와 SDK 프로젝트에 함께 등록하고, 두 `.filters`의 경로를
  실제 폴더와 맞춘다. CPU 소스는 `Tests/PhantomCore.Cpu.Tests.vcxproj`에도 등록한다.
- 테스트 프로젝트의 범위와 실행은 [Testing](Testing.md).

## Client 연결 경계

Client가 지원받는 엔진 표면은 `PhantomCore.h`와 `PhantomCore.lib`뿐이다([EngineIntegration](EngineIntegration.md)).
게임별 Scene ID, asset, 화면 전환 규칙, 게임 결과 데이터는 Client 저장소에 둔다.

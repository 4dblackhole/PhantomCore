# PhantomCore

Visual Studio 2022, C++20, DirectX 12 기반 Windows 게임 엔진. 게임 전용 코드는 없다.
소비 프로젝트에는 정적 라이브러리 `PhantomCore.lib` 하나와 공개 헤더 `PhantomCore.h` 하나를 준다.
공개 이름은 `PhantomCore` 네임스페이스에 있다.

처음이면 [Docs/EngineOverview.md](Docs/EngineOverview.md)부터 읽는다(기능·소유·소스 위치·Client 경계·문서 색인).

## 기능

| 기능 | 문서 |
| --- | --- |
| `Run` 메인 루프, Scene, 렌더 속도(주사율의 1배·2배·무제한), Raw Input QPC 이벤트, 3D mesh 인스턴싱과 절두체 culling | [EngineOverview](Docs/EngineOverview.md) |
| Visual2D: Sprite·위젯·Canvas(정중앙 원점, Y-up), 화면·월드·곡면 표면, worker 스레드 이미지 읽기, IME 입력칸·키보드 포커스 | [Visual2DArchitecture](Docs/Visual2DArchitecture.md), [Visual2DRendererLifecycle](Docs/Visual2DRendererLifecycle.md), [Visual2DPerformanceAndOwnership](Docs/Visual2DPerformanceAndOwnership.md) |
| 텍스트: DirectWrite 배치, glyph atlas, 글꼴 선택(`TextFont`), 굵기 | [TextRendering](Docs/TextRendering.md) |
| 오디오: 출력 API·장치, 비동기 로딩, DSP 예약 재생, bus·effect, 공통 PCM 디코딩, 속도 변환 | [AudioOutput](Docs/AudioOutput.md), [AudioPlayback](Docs/AudioPlayback.md) |
| 창 크기·모드·위치, 포인터 모양, 글자·IME 입력 호스트 | [WindowControl](Docs/WindowControl.md) |
| 충돌 질의, 수학 값 | [Collision](Docs/Collision.md), [Math](Docs/Math.md) |
| 빌린 포인터 검사(`Borrowed<T>`, `BorrowAnchor`): Debug에서 빌림이 남은 채 소멸한 객체를 멈춰 알림 | [BorrowedPointers](Docs/BorrowedPointers.md) |
| Win32 자원 RAII: `UniqueHandle`(HANDLE), `ComApartment`(COM apartment, 던지지 않는 `TryEnter`) | [EngineOverview](Docs/EngineOverview.md) |
| 완료된 화면 프레임 읽기(`RenderContext::ReadImage`), 프레임·이미지를 PNG 파일로 저장(`RenderContext::SaveImageFile`, `SaveImageFile`) | [ImageReadback](Docs/ImageReadback.md) |
| 창 밖에 그리기, 소리를 파일용으로 섞기, MP4 쓰기 | [VideoExport](Docs/VideoExport.md) |
| FPS/UPS·draw 수·루프 시간·그래픽 메모리 표본(`UpdateContext::performance`) | [PerformanceStatistics](Docs/PerformanceStatistics.md) |
| 진단: 시작 기록, 장치 끊김 보고서, 멈춤 감시, 크래시 덤프(`CrashDumpService`), `BackgroundWork`, `ThrownExceptionWatch`. 엔진은 파일을 만들지 않는다 | [EngineDiagnostics](Docs/EngineDiagnostics.md) |

## 저장소 구성

```text
Engine/       플랫폼, 오디오, 충돌, 도형, 수학, D3D12 그래픽, 코어, SDK
Tests/        공개 SDK 헤더만 쓰는 엔진 테스트와 스트레스 Client
Docs/         엔진 연결·기능 문서
Scripts/      검증 도구(스타일 검사: Docs/Testing.md)
PhantomCore.sln
```

기능별 프로젝트는 독립 개발과 탐색용이다. 게임은 `Engine/SDK/PhantomCore.vcxproj` 하나만 참조한다
([ProjectStructure](Docs/ProjectStructure.md)).

## 요구 사항

- Visual Studio 2022, MSVC v143, Windows 10/11 SDK
- FMOD Studio API for Windows: `FMOD_ROOT` 환경 변수 또는 `Directory.Build.props`가 찾는 기본 설치 경로
- 서브모듈 `Dependencies/PhantomAudio`(자체 믹서와 출력): `git submodule update --init --recursive`. 엔진을 빌드하면 그 안에서
  라이브러리가 같은 구성으로 빌드되고 `PhantomCore.lib`에 담긴다. 다른 곳에서 빌드한 것을 쓰려면
  `/p:PhantomAudioPackage=<include와 lib\x64\<구성>이 있는 폴더>\`를 준다

FMOD SDK 헤더·import library·DLL은 라이선스상 저장소에 넣지 않는다.

## 빌드

```powershell
& 'C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe' `
  PhantomCore.sln /m /t:Rebuild /p:Configuration=Debug /p:Platform=x64

& 'C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe' `
  PhantomCore.sln /m /t:Rebuild /p:Configuration=Release /p:Platform=x64
```

산출물은 `bin/x64/<Configuration>/`에 생긴다.

## Client 저장소에서 사용

- `YOUMU`는 이 저장소를 `Dependencies/PhantomCore` Git submodule로 고정한다. Client 프로젝트는 그 안의
  `Engine/SDK/PhantomCore.vcxproj`만 참조하고 엔진의 기능 헤더를 직접 include하지 않는다
  ([EngineIntegration](Docs/EngineIntegration.md)). 예외는 `Shared/`다: 표준 라이브러리만 쓰는 `FailContract` 헤더
  (`Shared/Contract/ContractFailure.h`)라 Client와 도메인 라이브러리가 `Shared`를 include 경로로 쓴다.
- 테스트: FMOD 없는 CPU 검사(`Tests/PhantomCore.Cpu.Tests.vcxproj`, Debug·Release·QA CI)와 SDK·장치 검사
  (`Tests/PhantomCore.Collision.Tests.vcxproj`). 범위와 실행법은 [Testing](Docs/Testing.md).

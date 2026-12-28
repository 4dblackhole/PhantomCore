# PhantomCore 전체 안내서

엔진의 기능·소유·소스 위치·Client 경계와 기능 문서의 색인. 상세 계약은 각 기능 문서가, 확정된 결정은 [Decisions](Decisions.md)가 소유한다.

## 1. 가장 먼저 알아야 할 것

- 환경: Windows, Visual Studio 2022, C++20, DirectX 12.
- Client에 주는 것은 정적 라이브러리 `PhantomCore.lib` 하나와 공개 헤더 `PhantomCore.h` 하나다.
  Client는 `Engine/SDK/PhantomCore.vcxproj`만 참조하고 `PhantomCore.h`만 include한다([연결](EngineIntegration.md), [ENG-01.2](Decisions.md#eng-01-경계와-공개-면)).
- 공개 이름은 `PhantomCore` 네임스페이스에 둔다. 전역 별칭은 없다. 내부 링크는 익명 네임스페이스.
- `Engine/SDK/PhantomCore.h`는 생성 파일이다. 원본 기능 헤더를 고치면 빌드가 `Engine/SDK/GenerateCoreHeader.ps1`로 다시 만든다.
  생성 결과도 커밋한다. CPU CI가 커밋본이 생성 결과와 같은지 보고([생성 헤더 검사](Testing.md#생성-헤더-검사)),
  GitHub PR diff에서는 생성 파일로 접힌다(`.gitattributes`, [ENG-01.4](Decisions.md#eng-01-경계와-공개-면)).
- 공개 헤더 목록과 선언 순서는 `Engine/SDK/PublicHeaders.props` 한 곳에 둔다(생성기와 MSBuild가 공유, [ENG-01.6](Decisions.md#eng-01-경계와-공개-면)).
  경로는 저장소 루트 기준, 조건 없음. 생성기가 내부 include를 지우므로 선언 순서가 곧 의존 순서다.
- 공개 API에 FMOD·D3D12 타입을 노출하지 않는다. FMOD는 기본 오디오 backend일 뿐이다([ENG-01.3](Decisions.md#eng-01-경계와-공개-면)).
- 게임 규칙, Scene ID, 게임 asset, 화면 전환 정책은 Client 저장소에 둔다([ENG-01.1](Decisions.md#eng-01-경계와-공개-면)).

## 2. 5분 시작 경로

1. 저장소 루트 `AGENTS.md`를 읽는다.
2. [3절](#3-전체-구조와-주요-기능)에서 소유 폴더를, [13절](#13-문서-색인)에서 기능 문서를 찾는다.
3. Client는 `IGameClient`를 구현하거나 `SceneGameClient`를 상속한다(여러 Scene이면 후자, `RegisterScenes`에서 등록).
   진입점은 `PhantomCore::Run(std::make_unique<MyGameClient>())`다([EngineIntegration](EngineIntegration.md)).
4. `GameScene::Initialize`에서 리소스를 만들고, `Update`에서 상태를 바꾸고, `Render`에서 제출하고, `Shutdown`에서 놓는다.
5. 검증은 `AGENTS.md`의 검증 절과 [Testing](Testing.md)을 따른다.

- `Run`은 실행을 끝낸 예외를 디버그 출력에 남기고 실패 종료 코드를 돌려준다. 숨김 실행(`EngineConfig::showWindow=false`)은
  오류 창을 띄우지 않는다. 초기화된 Client는 renderer·audio가 살아 있는 동안 `Shutdown`된다(검증: `--headless-error`).
- `EngineConfig::diagnostics`로 시작 기록, 장치 끊김 보고서, 치명적 오류, 멈춤을 Client가 받는다([엔진 진단 기록](EngineDiagnostics.md)).
- `RunWithGraphicsDiagnostics`는 같은 실행 뒤 GPU 오류·손상 메시지를 `GraphicsDiagnostics`로 돌려준다(테스트용). 상태는
  `Collected`(문제없으면 빈 목록), `Unavailable`, `ReadFailed`이고 종료 코드와 따로 본다.

## 3. 전체 구조와 주요 기능

| 영역 | 위치 | 책임·공개 개념 |
| --- | --- | --- |
| 애플리케이션 | `Engine/Core/App` | `Run`, subsystem 생성·메인 루프·종료 순서, `RenderSchedule`, 멈춤 감시(`MainLoopWatch`) |
| Client 계약 | `Engine/Core/Client` | `IGameClient`, `SceneGameClient`, `EngineConfig`, `EngineServices`, `UpdateContext` |
| 진단 | `Engine/Core/Diagnostics`, `Engine/Platform.Win32/System` | `IEngineDiagnosticSink`, 장치 끊김 보고서, `CrashDumpService`, `BackgroundWork`, `ThrownExceptionWatch`; [엔진 진단 기록](EngineDiagnostics.md) |
| 렌더 프레임 계약 | `Engine/Core/Rendering` | `RenderContext`(크기·프레임 번호·렌더 서비스·`ReadImage`·`SaveImageFile`), `ClearColor`, `RgbaImage`, `FrameImage`(창 밖 프레임의 그림, [VideoExport](VideoExport.md)), `ImageFileSave`·`SaveImageFile`(PNG 쓰기) |
| Scene | `Engine/Core/Scene` | `GameScene`, `SceneManager`, factory, 지연 전환, 수명 정책 |
| 공통 시스템 | `Engine/Core/System` | `Camera`, `TransformNode`, `MeshInstance`, `HighResolutionClock`, `LazyValue`(바뀔 때만 다시 만드는 파생값. Camera 행렬·월드 행렬·Visual2D 그리기 순서가 쓴다), `ScopeGuard`(실패한 단계를 되돌리는 RAII. 성공하면 `Dismiss`) |
| Visual2D Core | `Engine/Core/Visual2D` | backend-neutral Node·component·Canvas·입력 라우팅·키보드 포커스·입력칸·겹침 층·Surface, `ScreenVisual2DManager`. 컨트롤은 `Controls/`(공통 스타일, 스크롤 영역, 스크롤바, 목록, 드롭다운, 버튼 스타일, 스위치, 탭 묶음, 슬라이더, 숫자 상자(정수·실수, 끌기·휠·↑↓·입력), 팝업 메뉴, 툴팁, 흐르는 글자, 대화상자 틀 `Modal`). 글 폭 추정·줄바꿈은 `Text/TextWrap`, 검색 비교(소문자·한글 자모·낱말)는 `Text/SearchText` |
| 글자 편집 | `Engine/Core/Text` | 순수 편집 버퍼·키 표·글자 경계·caret 위치(의존 없음) |
| 수학 | `Engine/Math` | `Float2/3/4`, `Float4x4`, 행렬·좌표 변환; [Math](Math.md) |
| 입력·창·시스템 | `Engine/Platform.Win32` (`Input`, `Window`, `System`) | HWND·메시지 펌프, 포인터 모양, Raw Input(Virtual-Key, QPC), 글자·IME 이벤트와 `ITextInputHost`, 실행 경로; [WindowControl](WindowControl.md) |
| 오디오 | `Engine/Audio` (`System`, `Backend/Fmod`, `Backend/PhantomAudio`, `Decode`, `Processing`, `ThirdParty`), `Dependencies/PhantomAudio`(서브모듈) | backend-neutral `AudioSystem`, FMOD backend, PhantomAudio backend(자체 믹서와 출력은 그 저장소에 있다), PCM 디코딩, 속도 변환 |
| 충돌 | `Engine/Collision/Query` | 렌더러와 무관한 stateless 질의 |
| Geometry | `Engine/Geometry` (`Shape`, `Primitive`) | `Shape`, 정점, 사각형·곡면·정육면체·구 |
| D3D12 Graphics | `Engine/Graphics.D3D12` (`Renderer`, `Mesh`, `Texture`, `Text`, `Visual2D`, `Shader`) | device·swap chain·프레임 자원, mesh/material, texture, text, Visual2D 그리기, 내장 셰이더 |
| 통합 SDK | `Engine/SDK` | `PhantomCore.lib`, 생성된 `PhantomCore.h` |
| 계약 위반 | `Shared/Contract`(헤더 하나), `Engine/Platform.Win32/System` | `FailContract`(버그를 그 자리에서 끝냄)와 실행 파일마다 정의하는 `ReportContractFailure`, 덤프 서비스로 넘기는 `ReportContractFailureToCrashDump`. 표준 라이브러리만 쓰는 엔진 기능의 일부라 엔진을 쓰는 도메인 라이브러리도 엔진 구현 없이 include한다. 엔진 API의 전제 위반(잘못된 인자·상태: Camera·MeshInstance·TransformNode·Visual2D 노드와 컴포넌트·Canvas·표면·Geometry의 Shape)은 이것으로 끝낸다 |

#### 게으른 갱신(확정 설계)

바뀐 것에서 파생되는 값은 setter에서 바로 다시 계산하지 않는다. setter는 값을 "낡음"(dirty)으로만 표시하고, 값은 읽을 때(`const` get) 한 번
계산한다. 정리·최적화·리팩터링으로 setter마다 즉시 갱신으로 바꾸지 않는다(바꾸려면 사용자 결정이 먼저다, [ENG-03.1](Decisions.md#eng-03-갱신-방식)).

| 값 | 낡음 표시 | 계산하는 때 |
| --- | --- | --- |
| `Camera` 뷰·투영 행렬, 뷰투영 행렬, 절두체 | `SetPosition`·`SetYawPitchRadians`·`SetPerspective` 등 | `ViewMatrix`·`ProjectionMatrix`·`ViewProjectionMatrix`·`Frustum` |
| `TransformNode` 월드 행렬 | 자기와 자식 부분트리에 낡음을 퍼뜨림(`MarkWorldDirty`) | `WorldMatrix` |
| `Visual2DNode` 자식 그리기 순서 | `AddChild`·`RemoveChild`·`SetZIndex` | 그리기·hit test |
| `TextVisualComponent` 글자 내용·측정값 | 글자·글꼴·크기·굵기·정렬·caret 요청 setter(비우기만) | `AppendDrawPackets` |

- 공용 부품은 `LazyValue`다(`Invalidate`, `Get(fill)`, 시험용 `Made()`). `mutable`은 이 `LazyValue`와 `TextVisualComponent`의 내용에만
  `style-allow(mutable): lazy, ...`로 허용하고, 계산 횟수 세기는 `counter,`다.
- 읽는 쪽은 한 스레드에서 읽는다(`const`이지만 스레드 안전하지 않다).
- 시험: `TestLazyWorkIsDoneOnRead`가 setter를 여러 번 부르고 두 번 읽어 계산이 읽을 때 한 번만 일어남을 센다(`Made()`·`ViewBuilds`·
  `WorldBuilds`·`PaintOrderBuilds`·`ContentBuilds`). 즉시 갱신으로 바꾸면 실패한다.

프로젝트와 의존 방향(`ProjectReference` 기준):

- `PhantomCore.Platform.Win32`, `PhantomCore.Audio`, `PhantomCore.Collision`, `PhantomCore.Geometry`: 참조 없음.
- `PhantomCore.Graphics.D3D12` → Collision, Geometry.
- `PhantomCore.Engine`(`Engine/Core`, `Engine/Math` 포함) → Audio, Graphics.D3D12, Geometry, Collision, Platform.Win32.
- `PhantomCore`(SDK): 모든 엔진 소스를 직접 빌드해 lib 하나로 만든다. Client와 테스트가 참조하는 유일한 프로젝트.

기능 프로젝트는 소유 경계와 독립 빌드용이다. 폴더·테스트 프로젝트는 [ProjectStructure](ProjectStructure.md).

## 4. 실행과 객체 수명

```text
Client wWinMain → Run(unique_ptr<IGameClient>)
  → D3D12Renderer(하위 Mesh·Texture·Text·Visual2D), AudioSystem(+backend), InputState, Win32Window 생성
  → EngineServices(비소유 참조)로 Client Initialize
  → 루프: Update는 가능한 한 자주, Render는 렌더 마감에만
  → renderer.WaitForGpu() → Client Shutdown → AudioSystem Shutdown
  → 지역 객체 소멸: window → input → audio → renderer
```

근거: `Engine/Core/App/Engine.cpp`, `Engine/Core/Client/SceneGameClient.h`. 실제 게임의 시작·종료 순서는 Client 저장소
`Docs/Architecture/ExecutionFlow.md`에 있다.

소유 규칙:

- `Run`이 지역 객체로 `D3D12Renderer`, `AudioSystem`, `InputState`, `Win32Window`를 소유하고 Client를 `unique_ptr`로 받는다.
- `D3D12Renderer`가 `MeshRenderSystem`·`TextRenderSystem`·`Visual2DRenderSystem`을, `AudioSystem`이 backend(`FmodAudioBackend`)를 소유한다.
- `SceneGameClient`가 `SceneManager`, `AudioPlaybackManager`, `ScreenVisual2DManager`를 소유한다.
- 실행이 실패하면 GPU 완료를 시도한 뒤 Client와 오디오를 정리한다. GPU 대기도 실패하면 원래 오류를 보존하고 정리를 계속한다.
- `EngineServices`의 참조는 Initialize부터 Shutdown 시작까지 유효한 빌린 참조다. Scene은 사본을 보관할 수 있으나 해제하지 않고,
  Shutdown에서 관찰자를 먼저 버린다. `RenderContext`·`UpdateContext`는 프레임 밖에 보관하지 않는다.
- `UpdateContext::cameToFront`는 창이 다른 프로그램 뒤에 있다가(다른 프로그램이 활성이거나 창이 최소화됨) 다시 앞으로 온 첫
  Update에서만 true다(`WindowFrontWatch`, 시작은 앞으로 셈). Client는 그때 밖에서 바뀐 파일을 다시 확인할 수 있다.
- `UpdateContext::inBackground`는 창이 다른 프로그램 뒤에 있거나 최소화된 동안 참이다(`cameToFront`가 끝내는 구간). 앞에 있을 때만
  쥐고 있을 것(혼자 쥔 오디오 장치)을 놓는 데 쓴다.
- 창 크기는 `EngineServices::window`로 필요할 때 조회한다. 조회·알림 계약은 [창 크기 제어](WindowControl.md)에 있다.
- Windows가 세션을 끝내면 main loop 도중에 `IGameClient::OnSessionEnding()`을 부른다. 그 뒤 `Shutdown` 없이 프로세스가 끝날 수
  있다([세션 종료](WindowControl.md#세션-종료)).
- `SceneManager`가 Scene factory와 Scene 객체를 소유한다.
- `SceneGameClient::ScreenVisuals()`가 화면 Canvas와 이미지 등록을 소유한다. Scene은 `CreateOwnedCanvas()`의 이동 전용 handle과
  빌린 node 포인터(`Borrowed<Visual2DNode>`)만 보관한다. 월드·곡면 Canvas와 `MeshInstance`는 Scene이 소유한다.
- 프레임 자원은 제출된 mesh/material/texture handle을 fence 완료까지 붙잡는다. Scene을 지운 직후에도 GPU 참조가 안전하다.
- raw pointer는 따로 적지 않으면 비소유 참조다.
- 호출보다 오래 남는 빌림(멤버, 저장한 콜백의 대상)은 `Borrowed<T>`로 두고, 빌려 주는 객체는 `BorrowAnchor`를 갖는다.
  검사 구성(Debug 기본)은 빌림이 남은 채 객체가 소멸하면 바로 멈춘다. 계약: [빌린 포인터 검사](BorrowedPointers.md).
- Win32 자원의 RAII는 공개 도우미 둘을 쓴다(공개 헤더는 `Windows.h`를 넣지 않는다).
  - `UniqueHandle`: HANDLE 하나를 소유하고 Reset·소멸 때 한 번 닫는다. `nullptr`와 `INVALID_HANDLE_VALUE`는 둘 다 "없음"이다.
  - `ComApartment`: 이 스레드의 COM apartment. 성공한 진입만 끝에서 되돌린다. 생성자는 실패를 던지고(엔진 시작),
    `TryEnter`는 던지지 않고 `Result()`(HRESULT)로 알린다(파일 대화 상자, 셸).
- 가변 상태는 객체가 값 멤버로 소유하고 빌려준다. 싱글턴·정적·`thread_local` 상태를 두지 않는다(예: draw call 수는
  `D3D12Renderer`의 `FrameDrawRecorder`, Visual2D 노드 ID는 `NodeIdSource`). 예외 셋은
  [프로세스 전체 상태](EngineDiagnostics.md#프로세스-전체-상태)에 있다.

## 5. 시간·입력·렌더 스케줄

렌더 스케줄(`Engine/Core/App/RenderSchedule.h`):

- `Update`는 `Sleep`·VSync 대기 없이 가능한 한 자주 불린다. `Render`는 마감에 닿을 때만 불린다([ENG-04.1](Decisions.md#eng-04-시간입력렌더)).
- 기준 속도: 창이 있는 모니터의 주사율. `EngineConfig::renderRateOverrideHz`로 바꾼다(비었거나 1 이하면 주사율).
- 모니터 주사율은 `QueryDisplayConfig`의 분수 값(예: 59.94 Hz)을 쓴다. 정수 명목 값으로 렌더하면 약 1 Hz 어긋나
  1초쯤마다 한 프레임이 겹치거나 빠진다. 분수 값을 못 얻으면 명목 값을 쓴다.
- 마감보다 한 간격 넘게 늦으면 밀린 프레임을 몰아 그리지 않고 마감을 지금부터 다시 잡는다.
- 오디오 service update는 별도 마감(`EngineConfig::audioUpdateRateHz`, 기본 500)을 쓰고 렌더를 제한하지 않는다.

| 설정 | 기본 | 뜻 |
| --- | --- | --- |
| `EngineConfig::renderRateMode` | `Display` | `Display` 기준의 1배, `DisplayDouble` 2배, `Unlimited` Update마다 Render 한 번 |
| `EngineServices::renderRateControl` (`IRenderRateControl`) | - | 실행 중 모드 변경. 게임 루프 스레드에서 호출, 다음 루프부터 적용 |
| `EngineConfig::backgroundRenderRateHz` | `DefaultBackgroundRenderRateHz` = 30 | 뒤에 있을 때 Render 상한. 비우거나 1 이하면 끔 |

뒤에 있을 때(보이는 창 앞에 다른 프로그램의 창, `WM_ACTIVATEAPP`):

- Render만 상한 이하로 줄인다([ENG-04.3](Decisions.md#eng-04-시간입력렌더), 모드 간격이 더 길면 그 간격). Update·입력 시각·오디오는 그대로라 CPU 사용량은 줄지 않는다.
- 같은 프로세스의 창(대화 상자)이 앞이면 앞에 있는 것으로 본다. 숨긴 창은 제한하지 않는다. 최소화된 창은 그리지 않는다.
- 다시 앞에 오면 그 루프에서 한 장 그리고 원래 속도로 돌아간다.
- 기록: `render rate: background 30 Hz` / `render rate: foreground`. 한 줄 뒤 10초 동안의 변화는 횟수(`(n focus changes)`)로 묶는다.

입력:

- 기준 입력은 Win32 Raw Input이다. 키는 Virtual-Key 값(`VK_SPACE`, `'W'`)으로 조회한다. 엔진 키 enum은 없다([ENG-04.2](Decisions.md#eng-04-시간입력렌더)).
- 키는 누른 물리 키다(`NormalizeRawKey`, `Engine/Platform.Win32/Input/Win32RawKeys`). Shift·Ctrl·Alt는 왼쪽·오른쪽으로 나눈다.
  자판 배열이 수정 키와 함께 누른 문자 키를 IME 키로 알리면(한국어 배열의 Alt+= → `VK_JUNJA`) 그 문자 키로 되돌린다.
  IME 키 자체(한/영, 한자, 한국어 배열의 오른쪽 Alt·Ctrl)는 그대로다. 같은 키의 누름과 뗌은 늘 같은 값이다.
- `InputState`는 한 Update의 이벤트를 순서대로 보존한다. 256개는 초기 예약량이고 상한이 아니다. 저장 메모리 부족은
  Win32 callback 밖에서 오류로 알려 불완전한 입력을 Client에 주지 않는다.
- 리듬 판정은 렌더 프레임이나 현재 key state가 아니라 `InputState::Events()`의 순서와 QPC 시각을 쓴다.
- 입력 이벤트의 QPC 시각은 루프가 창 메시지를 처리할 때 정해진다. `Unlimited`에서는 모든 루프에 Render가 들어가므로
  입력 시각 오차가 프레임 한 장의 시간까지 늘 수 있다. 판정 정밀도가 중요한 Client는 제한 모드를 기본으로 둔다.
- Alt나 F10만 눌렀다 떼도 창 메뉴 루프(`SC_KEYMENU`)에 들어가지 않는다(그 모달 루프가 Update를 멈추기 때문).
  Alt+문자 키도 경고음이 나지 않는다. Alt+Space, Alt+F4, Alt+Tab은 그대로 동작한다.
- 글자 입력은 Raw 스트림과 따로다. `InputState::TextEvents()`가 그 Update의 편집 키(반복 포함)·문자·IME 조합·
  창 활성 변화를 메시지 순서대로 준다. QPC 시각은 없고 판정 근거가 아니다. `Events()`의 종류·순서·시각은 그대로다.
- 글자 이벤트는 `EngineServices::textInput`(`ITextInputHost`, 창 없으면 null)이 활성일 때만 기록된다. 활성이 아니면
  IME를 창에서 떼어 한글·일본어 모드여도 게임 화면에 조합이 생기지 않는다. 입력칸 포커스는
  [Visual2D 키보드 포커스](Visual2DArchitecture.md#키보드-포커스와-입력칸)가 호스트를 켜고 끈다.
- 음악 동기화의 기준은 FMOD DSP clock이다. QPC와 DSP clock의 보정은 `AudioSystem` 뒤에 둔다([AudioPlayback](AudioPlayback.md)).

FPS/UPS·draw 수 통계는 [PerformanceStatistics](PerformanceStatistics.md).

## 6. Scene 사용 원칙

- 모든 경로는 `SceneManager::RegisterScene`으로 factory와 `SceneRetention::KeepAlive` 또는 `DestroyOnExit`를 등록한다.
- 전환은 `SceneManager::ChangeScene`으로 요청한다. 활성 Scene의 `Update`가 돌아온 뒤 적용되므로 Scene이 실행 중에 자신을 지우지 않는다([ENG-02.2](Decisions.md#eng-02-소유와-수명)).
- Scene ID와 어느 Scene으로 갈지의 정책은 Client가 소유한다. Scene 생성자에 "다음 Scene ID" 하나를 넣지 않는다.
- 일회성 리소스는 `Initialize`/`Shutdown`, 활성화마다 바뀌는 상태는 `BeginScene`/`EndScene`에 둔다.
- 모든 Scene 위에 그리는 게임 전체 오버레이(알림 등)가 포인터를 잡으면(그 위에 있거나, 그 위에서 시작한 누름이 눌려 있음)
  `SceneGameClient::ClaimsPointer`가 참을 돌려준다. 그 Update에서 Scene은 `InputState::WithoutPointer()`(마우스 버튼·이동·휠을
  빼고 포인터가 창 밖인 복사본)를 받고, `OnClientUpdated`는 원래 입력을 받는다. 오버레이를 누른 것이 그 밑 화면에 가지 않는다.
  입력 밖의 값(`cameToFront` 등)은 그대로 받는다.
- Scene이 받은 누름은 Scene의 것이다. 잡지 않은 Update에서 눌린 마우스 버튼이 모두 떼어질 때까지 엔진은 `ClaimsPointer`를
  묻지 않는다. Scene에서 시작한 끌기(슬라이더 등)는 오버레이 위를 지나도 이어진다(검증: `--pointer-claim`).

검증: `--scene-manager`(지연 전환, 보존 정책, 종료 순서).

## 7. Graphics·Geometry·인스턴싱

| 객체 | 역할 |
| --- | --- |
| `Shape` | CPU 정점·인덱스. D3D12 resource·Material·Transform을 넣지 않는다 |
| `GpuMesh` | `Shape`에서 만든 GPU resource와 로컬 Bounding Sphere |
| `MaterialInstance` | 엔진 공통 root signature/PSO와 texture 설정 |
| `MeshInstance` | `GpuMesh` + `MaterialInstance` + `TransformNode`의 Scene용 조합 |

- 여러 `MeshInstance`가 같은 `GpuMesh`·`MaterialInstance`를 공유하고 `Render`에서 `MeshInstance::Submit`을 부른다.
  `MeshRenderSystem`이 같은 mesh/material 조합을 인스턴싱으로 묶는다.
- `Submit`은 `Camera::Frustum()` 밖의 인스턴스를 넘기지 않는다. renderer는 Camera를 소유하거나 참조하지 않는다.
- 공개 타입은 메타데이터와 handle만 보인다. GPU 자원은 비공개 구현이 소유한다.
- 프레임 링 길이는 내부 `Renderer/FrameResources.h`의 `FrameCount` 하나다. back buffer 수는 따로 정한다
  ([그래픽 장치 시험 설정](EngineDiagnostics.md#그래픽-장치-시험-설정)).
- D3D12·DXGI·DirectWrite·WIC 실패는 `<작업> failed with HRESULT 0x8007000E.` 형식으로 알린다(`Platform.Win32/System/HResult.h`).
  버그만 낼 수 있는 실패(`E_INVALIDARG`, `E_POINTER`, `DXGI_ERROR_INVALID_CALL`, 엔진이 기록한 목록의 `Close`)는
  `RequireSucceeded`가, 엔진이 쓴 root signature의 직렬화 실패는 `SerializeRootSignature`가 계약 위반으로 끝낸다.
  장치 손실·메모리 부족 같은 실제 오류는 `D3D12Detail::ThrowIfFailed`의 예외로
  `Engine::Run` 한 곳에 모인다(장치 손실은 `GraphicsDeviceLostError`).
- 크기가 다른 이미지는 각각 독립 `Texture2D`다. `TextureSet`은 그 SRV descriptor 묶음이며 `Texture2DArray`가 아니다.
  인스턴스마다 texture index와 UV transform을 바꾼다. `MakeCoverUvTransform`은 비율이 다른 표면을 빈 곳 없이 중앙 crop한다.
- 이미지는 `LoadImageFile`(파일, `ImageFit`이면 그릴 크기만큼 읽음), `CreatePixelImage`(CPU RGBA8), `CreateCanvasImage`(Canvas를 한 번 그림)로 만들고 `ReleaseImage`로 놓는다.
  파일 이미지는 handle과 크기를 바로 받고, 픽셀은 worker 스레드가 읽어 프레임마다 나눠 올린다. 그때까지 그리지 않는다
  (`ImageStatus`, [파일 이미지 읽기](Visual2DPerformanceAndOwnership.md#파일-이미지-읽기)).
  화면 Canvas의 그림은 `ScreenVisual2DManager`의 이동 전용 `ImageLease`(참조 카운트를 세는 RAII 이미지 핸들)로 소유한다
  (마지막 `ImageLease`가 끝나면 놓음). `EngineConfig::releasedImages`를 주면 렌더러가 놓인 파일 그림을 그 한도 안에서 보관해
  같은 파일을 다시 읽지 않는다
  ([이미지 캐시](Visual2DRendererLifecycle.md#이미지-캐시), [픽셀 이미지](Visual2DRendererLifecycle.md#픽셀-이미지)).
- 파일 그림은 1×1까지 밉 단계를 갖는다(`TextureInfo::mipLevels`). 단계 크기·사슬 채우기는 공개 헤더
  `Rendering/ImageMipChain.h`(`MipLevelsOf`, `MipChainBytes`, `FillMipChain`)다
  ([밉맵](Visual2DPerformanceAndOwnership.md)).
- 공개 수학 값은 [Math](Math.md), 완료된 화면 프레임 읽기와 PNG 저장은 [ImageReadback](ImageReadback.md).

## 8. Visual2D·Sprite·위젯·곡면

Sprite·버튼·라벨·드롭다운은 상속 계층이 아니라 같은 `Visual2DNode`에 component를 조합한다.

component 종류와 조합은 [Visual2DArchitecture](Visual2DArchitecture.md)에 있다.

- Canvas 논리 좌표는 정중앙 원점, `+Y`가 위다. Win32 화면 픽셀은 입력·제출 경계에서 변환된다.
- `SceneGameClient::ScreenVisuals()`가 화면 Canvas의 생성·이미지 등록·Update·resize·제출을 맡는다. Scene은
  `RenderContext::visual2DRendering`을 부르지 않고 표시 상태만 기록한다. 평면·곡면·render texture pass는 Scene이 직접 한다.
- 곡면 UI는 Canvas를 render texture에 그린 뒤 mesh에 샘플링한다(`MeshUvVisual2DSurface`).

상세: [Visual2DArchitecture](Visual2DArchitecture.md)(구조·입력·합성 순서),
[Visual2DRendererLifecycle](Visual2DRendererLifecycle.md)(renderer 소유·이미지 수명),
[Visual2DPerformanceAndOwnership](Visual2DPerformanceAndOwnership.md)(BVH·Z-Order·GPU 소유),
Client `Docs/Features/Visual2DGuide.md`(게임 코드에서 쓰는 법). 엔진 동작을 바꾸면 엔진 문서를, 사용 방법만 바뀌면 Client 가이드를 고친다.

## 9. 오디오

`AudioSystem`이 공개 facade이고 기본 구현은 `FmodAudioBackend`다. PhantomAudio 백엔드(`PhantomAudioBackend`)는 factory를 주면 쓴다. wav·음악 clip은 Client가 소유한다.
FMOD SDK와 DLL은 저장소에 없으며 배포 게임이 FMOD 라이선스 요건을 지켜야 한다.

- [AudioOutput](AudioOutput.md): output API(AUTO/WASAPI/ASIO), 장치 선택, DSP buffer, PhantomAudio 백엔드가 라이브러리에 잇는 방식.
- [AudioPlayback](AudioPlayback.md): Clip·Voice, 비동기 로딩, DSP 예약 재생, bus·effect, clock snapshot, PCM 디코딩, 속도 변환,
  `SceneGameClient::AudioPlayback()`의 Scene 사이 재생 관리.

## 10. 충돌

렌더링·Scene 소유와 무관한 stateless 질의다. 무한 직선·ray·선분을 구분하고 경계 접촉도 충돌로 본다.
잘못된 입력(음수 크기, 0 방향)은 예외가 아니라 충돌 없음이다. 질의 목록과 예제는 [Collision](Collision.md).

## 11. Text

공개 Text API는 위치·레이아웃 크기·정렬·글꼴 크기·색상을 픽셀 단위로 받는다. 내부는 DirectWrite 레이아웃과 D3D12 glyph atlas다.
Client가 배포하는 글꼴은 라이선스 파일을 함께 둔다. 글꼴 선택(`TextFont`), 굵기, 배치 캐시, 아틀라스 예산과 수명은
[TextRendering](TextRendering.md).

## 12. 작업 위치 결정표

| 바꾸려는 것 | 위치 |
| --- | --- |
| 게임 규칙, 판정, 결과, Scene ID, 게임 Scene·위젯 배치·문구·asset | Client |
| 재사용 가능한 엔진 기능 | [3절](#3-전체-구조와-주요-기능)의 소유 폴더 |
| backend-neutral 오디오 API / FMOD 호출 | `Engine/Audio/System` / `Engine/Audio/Backend/Fmod` |
| PhantomAudio 백엔드([잇는 방식](AudioOutput.md#phantomaudio-백엔드)) / 두 백엔드가 함께 쓰는 clip 로드 | `Engine/Audio/Backend/PhantomAudio` / `Engine/Audio/Decode/PcmSourceLoad` |
| 자체 믹서, 출력(WASAPI 공유 포함), 장치 따라가기 | `Dependencies/PhantomAudio`(별도 저장소, 문서도 거기) |
| Visual2D Node·입력 정책 / D3D12 그리기 | `Engine/Core/Visual2D` / `Engine/Graphics.D3D12/Visual2D` |
| Client에 공개할 새 헤더 | 원본 기능 헤더 + `Engine/SDK/PublicHeaders.props` |

기준은 "다른 게임에서도 같은 뜻으로 재사용되는가"다. 게임 규칙·표현 정책은 Client, backend와 무관한 계약은 Core,
API별 구현은 그 backend 프로젝트에 둔다.

## 13. 문서 색인

| 문서 | 읽을 때 |
| --- | --- |
| [ProjectStructure](ProjectStructure.md) | 폴더·프로젝트 경계 |
| [EngineIntegration](EngineIntegration.md) | 새 Client나 바이너리 SDK 연결 |
| [Decisions](Decisions.md) | 엔진의 확정 결정과 하위 ID |
| [Testing](Testing.md) | CPU 테스트, 장치 옵션, 스트레스, 스타일 검사 |
| [EngineDiagnostics](EngineDiagnostics.md) | 엔진 기록, 장치 끊김 보고서, 치명적 오류, 멈춤 감시, 크래시 덤프 |
| [PerformanceStatistics](PerformanceStatistics.md) | FPS/UPS·draw 수·루프 시간·그래픽 메모리 표본 |
| [WindowControl](WindowControl.md) | 창 크기·모드·위치, 포인터 모양, 글자·IME 입력 호스트 |
| [AudioOutput](AudioOutput.md) | FMOD, WASAPI/ASIO, 장치, DSP buffer |
| [AudioPlayback](AudioPlayback.md) | DSP 예약 재생, bus, voice, effect |
| [Collision](Collision.md) | 충돌 타입과 질의 계약 |
| [TextRendering](TextRendering.md) | 글꼴·글자·glyph atlas 수명 |
| [ImageReadback](ImageReadback.md) | 완료된 화면 프레임을 CPU 이미지로 읽기, PNG 파일로 저장 |
| [VideoExport](VideoExport.md) | 창 밖에 그리기, 소리를 파일용으로 섞기, MP4 쓰기 |
| [Visual2DArchitecture](Visual2DArchitecture.md) | Sprite·위젯·Canvas·입력 구조 |
| [Visual2DRendererLifecycle](Visual2DRendererLifecycle.md) | Visual2D renderer 소유와 Scene 경계 |
| [Visual2DPerformanceAndOwnership](Visual2DPerformanceAndOwnership.md) | BVH, 최소 Canvas, Z-Order, GPU 소유 |
| [Math](Math.md) | 공개 수학 값과 행렬 규약 |
| [BorrowedPointers](BorrowedPointers.md) | `Borrowed<T>`·`BorrowAnchor`, 검사 구성, 위반 보고 |

Client 저장소 문서: `Docs/Architecture/Overview.md`(프로젝트 의존과 Scene 구성), `Docs/Architecture/ExecutionFlow.md`
(실제 게임의 시작·프레임·종료), `Docs/Features/Visual2DGuide.md`(Sprite·위젯 사용법).

## 14. 새 작업 세션 체크리스트

1. 작업 저장소의 `AGENTS.md`를 읽는다. `git status -sb`, branch, `origin/main`, submodule gitlink를 확인하고 기존 변경을 보존한다.
2. 요청을 엔진 재사용 기능과 Client 게임 정책으로 나눈다([12절](#12-작업-위치-결정표)).
3. 공개 API를 바꾸기 전에 원본 header와 `PublicHeaders.props`를 함께 본다.
4. 검증은 엔진 `AGENTS.md`, Client 변경은 Client `Docs/Contributing/Verification.md`를 따른다.
5. 엔진과 Client를 함께 바꾸면 엔진을 먼저 병합하고 Client gitlink를 그 `main` 커밋으로 올린다.

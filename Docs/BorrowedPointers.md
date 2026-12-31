# 빌린 포인터 검사(Borrowed)

호출보다 오래 남는 비소유 포인터(멤버, 저장한 콜백의 대상)는 빌림이다. 빌림은 그 객체의 소유자가 객체를 없애기 전에 끝나야 한다.
`Borrowed<T>`가 그 포인터이고, 빌려 줄 수 있는 객체는 `BorrowAnchor`를 갖는다. 소스: `Engine/Platform.Win32/System/Borrowed.h`(의존이 없는 맨 아래 층이라 모든 엔진 영역이 쓴다).

## 검사 구성

| 구성 | `Borrowed<T>` | `BorrowAnchor` | 위반 |
| --- | --- | --- | --- |
| 검사함(`PHANTOMCORE_CHECK_BORROWS` 1: Debug 기본, QA) | 포인터와 빌림 기록(앞뒤 연결, 빌린 자리) | 빌림 목록·수와 잠금 | 프로세스를 바로 멈춘다 |
| 검사 안 함(0, Release 기본) | `T*` 하나와 같은 크기, trivially copyable | 빈 타입 | 검사하지 않는다 |

- QA 구성은 Release(최적화, `/MT`, `_DEBUG` 없음)에 검사를 켠 것이다. 모든 엔진 프로젝트와 `PhantomCore.sln`에 있고,
  `Directory.Build.props`가 `PHANTOMCORE_CHECK_BORROWS=1`을 정의한다. 사람이 시험하는 실행(Client의 감시 모드)이 쓴다.
- 매크로를 미리 정의하면 그 값을 쓴다. 엔진 라이브러리와 `PhantomCore.h`를 include하는 모든 코드가 같은 값이어야 하고,
  다르면 링크가 실패한다(`#pragma detect_mismatch("PhantomCoreBorrowChecks", ...)`).
- 검사 비용은 빌림을 만들고 복사하고 끝낼 때의 잠금 한 번이다. 역참조(`->`, `*`)는 빈 빌림인지만 본다.

## 빌려 주는 객체

- `BorrowAnchor`를 마지막 멤버로 두고 `const BorrowAnchor& Borrows() const noexcept`로 돌려준다(`Lendable`).
  마지막 멤버는 가장 먼저 소멸하므로, 검사할 때 이름 같은 나머지 멤버가 아직 살아 있다.
- 검사하지 않는 구성에서 크기가 늘지 않도록 `[[msvc::no_unique_address]]`로 선언한다. 멤버가 앵커뿐인 인터페이스는 예외로,
  MSVC가 구현 객체마다 8바이트를 더한다(앱에 몇 개뿐인 객체라 그대로 둔다).
- 객체를 복사·이동하면 새 객체이므로 빌림이 없고, 원본은 자기 빌림을 그대로 갖는다. 객체에 대입해도 자기 빌림은 그대로다.
- 보고에 쓰는 이름(`Name()`)은 `BorrowAnchor`를 가진 클래스나 그 기반의 멤버여야 한다. 기반에 앵커를 두면 파생 클래스의 멤버가
  먼저 소멸한 뒤 검사하므로, 앵커는 이름을 따로 복사해 두지 않는다(검사 구성에서도 대상마다 할당하지 않는다).
- const 객체도 빌릴 수 있다(`Borrowed<const T>`). 빌림 목록은 객체의 값이 아니라 객체에 대한 기록이라 `mutable`로 둔다
  (Rust의 `RefCell`이 빌림 수를 세는 것과 같다).

## Borrowed\<T\>

| 동작 | 계약 |
| --- | --- |
| 기본 생성 | 비어 있다 |
| `Borrowed(T&)` | 그 객체를 빌린다. 빌린 자리(`std::source_location`)를 기록한다. `T`는 이때 완전한 `Lendable` 타입이어야 한다(멤버 선언에서는 불완전해도 된다) |
| `explicit Borrowed(T*)` | null이 아니면 빌리고 null이면 비어 있다. 없을 수 있는 포인터(예: `Initialize`가 빌려 주는 것)를 받을 때 쓴다 |
| 복사·대입 | 새 빌림이다. 처음 빌린 자리를 이어받는다. 자기 대입은 아무것도 바꾸지 않는다 |
| 이동 | 복사와 같다(`T*`와 같음). 원본은 리셋하거나 소멸할 때까지 빌림을 유지한다. 검사 구성에서는 기록이 주소에 묶이므로 옮길 때마다 새 자리로 다시 연결된다(`std::vector`가 커질 때 포함). 그래서 trivially copyable은 검사 안 함에서만이다 |
| 변환 | 파생 → 기반, `T` → `const T`. 같은 `BorrowAnchor`에 등록한다 |
| `Reset()`, 소멸 | 빌림을 끝낸다 |
| `Get()`, `->`, `*`, `explicit operator bool`, `==` | `T*`처럼 쓴다. 빈 빌림을 `->`·`*`로 쓰면 위반이다(`Get()`은 null) |

## 빌려 주는 엔진 타입

| 영역 | 타입 |
| --- | --- |
| Visual2D | `Visual2DNode`, `NodeIdSource`, `Visual2DCanvas`, `ScreenVisual2DManager`, `Visual2DInputRouter`, `Tooltip`, `Visual2DRenderSystem` |
| 그리기 | `MeshRenderSystem`, `TextRenderSystem`, `TextRenderStatistics`, `IOffscreenRenderer` |
| 오디오 | `AudioSystem`, `AudioPlaybackManager`, `BackgroundRelease` |
| 창·입력·실행 | `IWindowSize`(`IWindowControl` 포함), `ITextInputHost`, `InputState`, `IRenderRateControl`, `CrashDumpService`, `IGameClient`, `IEngineDiagnosticSink` |
| 장면·변환 | `TransformNode`, `GameScene`, `EngineServices` |

- 인터페이스(`IWindowSize`, `ITextInputHost`, `IRenderRateControl`, `Visual2DRenderSystem`, `IGameClient`, `IEngineDiagnosticSink`)는 앵커를 인터페이스에 둔다. 구현은 따로
  할 일이 없고, 검사는 구현의 멤버가 소멸한 뒤에 한다.
- 엔진 안의 빌림도 `Borrowed`다: `ScreenCanvasHandle`·`ImageLease`·`ImageAliasLease`의 관리자, 관리자의 `Visual2DRenderSystem`,
  `Modal`·`Tooltip`의 Canvas, 키보드 포커스의 Canvas와 입력 호스트, 겹침 층의 Canvas 루트, `Win32Window`·입력 호스트의 `InputState`.
- 소유자를 가리키는 위쪽 포인터(노드의 `Parent()`, 컴포넌트의 `Owner()`, `TransformNode`의 부모)와 `Modal`의 scrim도 `Borrowed`다.
  `~Visual2DNode`가 컴포넌트와 자식을 먼저 정리해 빌림이 앵커 검사보다 먼저 끝나도록 순서를 맞춘다.
  `Visual2DOverlayLayer`의 `ownerNode`는 제거 뒤에 다시 찾는 캐시라서 raw pointer다.
- `EngineServices`와 `TextRenderStatistics`의 앵커는 집합체(aggregate) 초기화를 유지하려고 공개 멤버다.
- `EngineServices`가 빌려 주는 `meshRendering`·`textRendering`·`visual2DRendering`·`audio`·`window`는 `Borrowed`이고 비어 있지 않다.
  `Run`이 다섯 개를 모두 채우며, `EngineServices`를 직접 만드는 테스트도 모두 채운다.
- 노드마다 `NodeIdSource`를 하나씩 빌린다. 노드 수에 비례하는 빌림은 이것과 부모(`Parent()`)다.

## 위반과 보고

| 위반 | 멈추는 곳 |
| --- | --- |
| 빌림이 남은 채 객체가 소멸함(힙·값 멤버·지역 객체 모두) | 객체의 `BorrowAnchor` 소멸자 |
| 빈 `Borrowed`를 `->`·`*`로 씀 | 그 역참조 |

- 보고 글은 객체 타입과 이름(`Name()`이 있으면), 남은 빌림 수, 빌림마다 파일(줄)과 함수다. `FailContract`와 같은 길로 프로그램의
  `ReportContractFailure`(`Shared/Contract/ContractFailure.h`)에 넘기고 `std::terminate`를 부른다. 게임과 엔진 시험은
  `ReportContractFailureToCrashDump`로 넘겨 stderr·디버거 출력(`OutputDebugStringA`)에 쓰고 크래시 원인(`NoteCrashCause`)으로 남긴다.
  `CrashDumpService`가 있으면 Terminate 덤프의 comment stream과 관찰자의 `CrashDumpReport::cause`에 그 글이 남는다
  (콘솔·디버거가 없는 QA 실행용, [진단 기록](EngineDiagnostics.md#크래시-원인-글)).
- 고치는 순서: 빌림을 먼저 끝내고(`Reset`, 빌림을 든 구조체 제거) 객체를 없앤다. 멤버는 빌려 주는 객체를 먼저,
  빌림을 나중에 선언한다(나중 선언이 먼저 소멸).
- 검사하지 않는 구성은 이 위반을 잡지 않는다. 검사 구성(Debug)의 테스트와 smoke가 지나간 경로만 보장한다.

검증: `PhantomCore.Cpu.Tests`의 `BorrowedTests`. 위반은 같은 실행 파일을 `--borrow-violation <종류>` 자식 프로세스로 돌려
종료 코드와 보고 줄을 본다. CPU CI가 Debug·QA(검사함)와 Release(검사 안 함)를 모두 돌린다.
덤프의 comment stream과 관찰자의 원인 글은 `CrashDumpTests`의 `broken-borrow`(검사하는 구성만)가 본다.

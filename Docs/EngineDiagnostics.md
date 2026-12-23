# 엔진 진단 기록

게임이 꺼졌을 때 무슨 일이 있었는지 알 수 있게 `Run`이 아는 사실을 Client에 넘긴다.
엔진은 무엇을 기록할지만 정한다. 파일을 만들거나 창을 띄우지 않고, 어디에 남길지는 Client가 정한다.

| 선언(`PhantomCore.h`에 포함) | 내용 |
| --- | --- |
| `Engine/Core/Diagnostics/EngineDiagnostics.h` | 받는 쪽, 보고서, 설정(`EngineDiagnosticsConfig`). 필드 뜻은 헤더 주석 |
| `Engine/Platform.Win32/System/CrashDump.h` | 크래시 덤프 |
| `Engine/Platform.Win32/System/BackgroundWork.h` | 메인 루프 밖의 작업 표시 |
| `Engine/Platform.Win32/System/ThrownExceptionWatch.h` | 시험 전용 예외 계수 |

## 연결

Client는 `IEngineDiagnosticSink`를 구현해 `EngineConfig::diagnostics.sink`에 넣는다. 엔진은 받는 쪽을 소유하지 않으므로
`Run`이 끝날 때까지 살아 있어야 한다. 넣지 않으면 아무것도 기록하지 않는다. 아래 설정은 모두 `EngineConfig::diagnostics`의 필드다.

어느 함수도 예외를 던지면 안 된다. `Run`을 부른 스레드에서 불리는 셋은 빨리 돌아와야 한다.

## 무엇이 언제 오는가

| 함수 | 스레드 | 언제 |
| --- | --- | --- |
| `OnEngineRecord` | `Run` | 그래픽 장치를 만든 직후, 그 뒤로는 값이 바뀔 때마다. 줄바꿈 없는 ASCII 한 줄 |
| `OnGraphicsDeviceLost` | `Run` | 장치가 끊긴 것을 알았을 때 한 번. 엔진이 아무것도 해제하기 전 |
| `OnFatalError` | `Run` | 실행을 끝내는 예외마다 한 번. Client `Shutdown`과 엔진 서비스 해제 뒤 |
| `OnMainLoopStalled` | 감시 | 메인 루프가 정한 시간 동안 한 바퀴도 못 끝냈을 때, 멈춤마다 한 번 |
| `OnMainLoopResumed` | 감시 | 알린 멈춤이 풀렸을 때 |

시작 때 오는 줄(`gpuCrashDumps`를 요청하면 `gpu crash dumps: ...` 줄이 더 온다):

```text
graphics adapter: NVIDIA GeForce GTX 1060 3GB, vendor 10DE device 1C02, 3072 MB dedicated, driver 32.0.15.6094
swap chain: 1920x1080, 2 buffers, tearing allowed
device removed data: off
graphics options: validation off, adapter default
window: 1920x1080 Windowed, display 360 Hz, render rate Display
```

실행 중에는 값이 바뀔 때만 온다: `window size:`, `window mode:`, `display:`(주사율), `render rate:`(모드, 그리고
`background 30 Hz`/`foreground`: [렌더 스케줄](EngineOverview.md#5-시간입력렌더-스케줄)), `audio:`,
`text: every glyph atlas page ...`(아틀라스가 다 차 글자를 못 그림, 실행에 한 번), `graphics validation ...`,
`Visual2D image not read, it is not drawn: <경로>: <이유>`(handle을 준 뒤 디코드·업로드에서 실패한 파일 이미지마다 한 번.
경로의 ASCII가 아닌 글자는 `?`).

1초마다 달라지는 값은 줄로 보내지 않는다. `UpdateContext::performance`에 있다([성능 통계](PerformanceStatistics.md)).

## 그래픽 장치 끊김

- D3D12·DXGI 호출이 `DXGI_ERROR_DEVICE_REMOVED`, `_HUNG`, `_RESET`, `_DRIVER_INTERNAL_ERROR`로 실패하면
  `GraphicsDeviceLostError`를 던진다. `std::runtime_error`를 상속하고 문구도 같다(`<호출> failed with HRESULT 0x........`).
- 예외가 `Run`까지 올라오면 렌더러가 살아 있는 동안 `GraphicsDeviceLossReport`를 만들어 넘긴다. 다른 예외를 처리하다
  끊김을 알게 된 때도 같다(`failedCall`이 비어 있음).
- D3D12 디버그 레이어가 켜져 있으면 제거된 장치의 `CreateCommandAllocator`는 실패를 돌려주지 않고 레이어 안에서 프로세스를
  끝낸다. 그래서 allocator는 `Renderer/CommandAllocator.h`에서만 만들고, 만들기 전에 장치 제거 사유를 본다.
  확인과 호출 사이에 끊기면 막지 못한다. 다른 생성 호출은 스스로 실패를 돌려주므로 확인하지 않는다.
- 보고서 내용: 실패한 호출, 제거 사유, 마지막 프레임 번호와 크기, 마지막 프레임의 draw call 수, 그래픽 메모리,
  `extendedData`(DRED), GPU 크래시 덤프와 프레임 그리기 기록.
- 그 뒤는 평소의 실패 종료다: Client `Shutdown` → 엔진 서비스 해제 → `OnFatalError`. 엔진은 끊긴 장치를 되살리지 않는다.

## 장치 제거 추가 정보

`graphicsDeviceRemovedData`를 켜면 D3D12의 DRED를 켠다. 장치가 끊기면 `extendedData`에 명령 목록마다 한 줄,
페이지 폴트 주소 주변의 할당마다 한 줄을 담는다.

```text
command list Frame on queue Main queue: completed 41 of 57 operations; DrawInstanced DrawInstanced >> DrawInstanced ResourceBarrier
```

- `>>` 뒤가 GPU가 끝내지 못한 첫 동작이다. 명령 목록 이름은 엔진이 붙인다(`Frame`, `Texture upload`).
- 기본은 꺼짐이다. 모든 그리기 명령에 비용이 조금 있고 장치를 만들기 전에만 정할 수 있다. 크래시를 쫓을 때만 켠다.
  DRED가 없는 Windows에서는 켜도 꺼진 것으로 기록된다.

## 그래픽 장치 시험 설정

`graphics`(`GraphicsDeviceDiagnosticsConfig`)는 장치가 멈추거나 끊기는 원인을 가르는 시험용 스위치다. 기본값은 평소 동작이다.
장치와 swap chain을 만들 때 정해지고 실행 중에는 바뀌지 않는다.

| 필드 | 기본 | 뜻 |
| --- | --- | --- |
| `validation` | `Off` | `DebugLayer`: 모든 호출을 CPU에서 검사. `GpuBased`: 셰이더의 자원 접근까지 검사(몇 배 느림). Debug 빌드는 최소 `DebugLayer` |
| `validationMessageLimit` | 100 | 한 실행에서 기록으로 보내는 검증 메시지 수. 같은 종류는 세 번까지 |
| `adapter` | `DefaultAdapter` | `WarpAdapter`(소프트웨어, 드라이버를 거치지 않음), `AdapterIndex{index}`(DXGI 목록 순서), `AdapterName{part}`(이름 일부, ASCII, 대소문자 무시) |
| `allowTearing` | true | false면 찢어짐 허용 없이 만들고 표시 |
| `swapChainBuffers` | 2 | back buffer 수. 2 또는 3 |
| `waitableSwapChain` | false | 표시 대기열 최대 1프레임. 프레임마다 swap chain이 받을 수 있을 때까지 기다림(최대 1초) |

### 시작 기록

```text
swap chain: 1280x720, 3 buffers, tearing off by setting, waitable (latency 1)
graphics options: validation debug layer + GPU-based, adapter index 3 (not found, default used)
```

- 찢어짐: `allowed`, `off by setting`, `not supported`.
- 검증: `off`, `debug layer`, `debug layer + GPU-based`, `debug layer (debug build)`. 디버그 레이어가 없는 PC(Windows "Graphics Tools"
  미설치)는 `debug layer unavailable: ... running unchecked`를 남기고 검사 없이 실행한다. 엔진은 그것을 설치하지 않는다.
- 어댑터: `default`, `WARP`, `index N`, `name "..."`. 못 찾거나 장치를 못 만들면 기본으로 돌아가고
  `(not found, default used)`·`(no device, default used)`를 붙인다. 실제 어댑터는 `graphics adapter` 줄에 있다.

### 검증 메시지

`validation`을 켠 실행은 디버그 레이어의 경고·오류·손상 메시지를 `OnEngineRecord`로 보낸다.

```text
graphics validation error #1234: <디버그 레이어 설명>
graphics live object: Live ID3D12Device at 0x..., Refcount: 3
graphics validation summary: 0 corruptions, 0 errors, 2 warnings, 2 recorded, 0 dropped by the queue; 1 live object lines at shutdown
```

- 프레임을 마칠 때 꺼내 보내므로 `Run` 스레드에서만 온다. 장치가 끊긴 프레임의 남은 메시지는 `OnGraphicsDeviceLost`보다 앞에 온다.
- 한도를 넘은 메시지는 세기만 한다. 정보 수준은 보내지 않는다.
- 렌더러가 끝날 때 살아 있는 객체를 `graphics live object` 줄로(최대 40줄) 보내고 요약 한 줄로 끝낸다. 장치 자신은 늘 한 줄 나온다.
- 엔진이 만드는 자원에는 이름이 있다(`Back buffer 0`, `Glyph atlas page` 등). 검증 메시지·살아 있는 객체·DRED에 그 이름이 나온다.
- `validation`을 정하지 않은 Debug 빌드는 메시지를 대기열에만 남긴다(`RunWithGraphicsDiagnostics`가 읽음).
- 디버그 레이어와 GPU 기반 검증은 DRED처럼 프로세스 전체 설정이다. 한 번 켜면 그 프로세스의 다음 실행도 켜진 채다.

### 주의

- **찢어짐 끔:** 창이 모니터를 혼자 덮어 Windows가 합성을 건너뛰는 상태에서는 렌더와 Update가 화면 주사율에 묶인다
  ([창 제어](WindowControl.md)). 시험할 때 Update 수가 줄었는지 함께 본다.
- **버퍼 3장:** 프레임 자원 링(`FrameCount` = 2)은 그대로이고 back buffer만 는다. 자원 회수 규칙은 링 기준이라 바뀌지 않는다.
- **fence 대기:** 모든 fence 대기는 100ms마다 장치 제거 사유를 본다(`Renderer/FenceWait.h`). GPU가 멈춰 fence가 움직이지 않아도
  장치가 제거 사유를 보고하면 `GraphicsDeviceLostError`로 끝난다.
- **대기 가능 swap chain:** 프레임 시작에서 기다리므로 그만큼 Update가 늦게 돈다. 판정은 Raw Input의 QPC 시각을 쓰므로
  판정 시각은 바뀌지 않고, 입력이 다음 Update에 처리되기까지의 시간만 늘 수 있다.

## 치명적 오류 창

- `OnFatalError`가 `FatalErrorPresentation::Handled`를 돌려주면 엔진은 오류 창을 띄우지 않는다. `EngineDialog`면 문구만 담은 창을 띄운다.
- 숨김 실행(`showWindow=false`)에서는 어느 쪽이든 엔진 창이 없다.
- 엔진이 먼저 이 스레드의 메시지 큐를 비우므로 Client는 `OnFatalError` 안에서 바로 `MessageBox`를 띄워도 된다.

## 메인 루프 멈춤 감시

`mainLoopStallSeconds`에 0보다 큰 값을 넣으면 감시 스레드가 메인 루프의 진행을 0.25초마다 본다(`Engine/Core/App/MainLoopWatch`).
정한 시간 동안 한 바퀴도 못 끝내면 `OnMainLoopStalled`를 부른다. 이때 Client가 `CrashDumpService::WriteNow`로 덤프를 쓰면
메인 스레드가 어디에서 기다리는지 남는다.

- 멈춤으로 보지 않는 것: 창 자신의 루프(창 끌기·크기 조절, 메뉴, 모달 대화 상자), 디버거가 붙은 실행, PC 절전,
  루프 밖(Client `Initialize`·`Shutdown`, 오류 창).
- 알리는 길이는 실제보다 0.5초까지 짧을 수 있다.
- 정한 시간보다 긴 동기 작업(한 Update 안의 긴 로딩)은 멈춤으로 알린다. 그보다 넉넉히 큰 값을 쓴다.
- 창 메시지에 답하면서 멈춘 경우(메시지를 처리하며 기다리는 COM 호출)는 잡지 못한다.
- 받는 쪽이 없거나 값이 없으면 스레드도 만들지 않는다.

## 크래시 덤프

`CrashDumpService`가 살아 있는 동안 프로세스가 죽으면 `<폴더>/<접두사>-YYYYMMDD-HHMMSS-<사유>.dmp`를 남긴다.
`Run`과 무관하므로 Client는 `wWinMain` 맨 앞에서 만든다.

```cpp
// 인자: 폴더, 접두사, keepNewest, 관찰자. 실패하면 이유 문자열이 오고 게임은 덤프 없이 돈다.
auto dumps = PhantomCore::CrashDumpService::Start(PhantomCore::ExecutableDirectory() / L"Crash", L"mygame", 5, &observer);
```

| 사유(파일 이름) | 언제 |
| --- | --- |
| `crash` | 처리되지 않은 구조적 예외: 접근 위반, 스택 넘침 등 |
| `terminate` | `std::terminate`: 아무도 잡지 않은 C++ 예외, `noexcept` 밖으로 나간 예외 |
| `purecall` | 순수 가상 함수 호출 |
| `invalid-parameter` | C 런타임이 인자를 거부함 |
| `requested` 또는 준 이름 | `WriteNow`. 프로세스는 계속 돈다 |

- 내용: 모든 스레드의 호출 스택과 로드된 모듈(힙 없음, 수십 KB~수 MB). 모듈의 전체 경로가 들어가므로 사용자 이름이 보일 수 있다.
- 프로세스 안에서만 처리한다. 시스템 설정을 바꾸지 않고 파일은 PC 밖으로 나가지 않는다. Client는 import library를 추가하지 않는다.
- `Start`는 같은 접두사의 덤프를 새것부터 `keepNewest`개만 남긴다. `WriteNow` 뒤에도 같다.
- `Start`는 예외 대신 `std::variant<CrashDumpService, std::string>`을 돌려준다. 서비스는 옮길 수 없고 프로세스에 하나만 둔다.
- `ICrashDumpObserver::OnCrashDump`는 덤프 스레드에서 불린다. 프로세스가 손상된 상태이므로 미리 연 핸들과 고정 버퍼만 쓰고,
  할당하거나 잠금을 잡지 않는다.
- 잡지 못하는 것: 처리기를 거치지 않는 종료(`__fastfail`, 스택 버퍼 검사 실패), 덤프 스레드 자신의 고장,
  덤프 쓰기가 20초 안에 끝나지 않는 경우.

### 크래시 원인 글

프로세스를 스스로 끝내는 코드는 끝내기 직전에 `NoteCrashCause(글)`로 원인을 남긴다. 깨진 계약(`FailContract`)과 빌림 검사 실패
(`FailBorrowCheck`)는 프로그램의 `ReportContractFailure`로 보고하고, 덤프 서비스를 쓰는 프로그램은 그것을
`ReportContractFailureToCrashDump`(stderr·디버거·`NoteCrashCause`)로 넘긴다.

| 남는 곳 | 내용 |
| --- | --- |
| 덤프 | comment stream(`CommentStreamA`). 디버거가 덤프를 열 때 보인다 |
| 관찰자 | `CrashDumpReport::cause`(여러 줄일 수 있음). 원인이 없거나 `WriteNow`면 null |

- 처음 남긴 글만 쓴다. 나중 글은 버린다. `CrashCauseCapacity`(4096바이트)를 넘는 끝은 자른다.
- 서비스가 없으면 아무 일도 하지 않는다. 할당·잠금이 없어 어느 스레드에서나 부른다.

### 덤프 읽기

그 빌드의 실행 파일과 PDB가 필요하다(Client는 배포한 빌드마다 보관). Visual Studio에서 `.dmp`를 열거나 다음처럼 본다.

```powershell
cdb -z mygame-20261125-061530-crash.dmp -y <PDB가 있는 폴더> -c ".ecxr; k; q"
```

요청한 덤프(`WriteNow`)에는 예외 정보가 없으므로 `.ecxr` 대신 `~*k`로 모든 스레드를 본다. 메인 스레드는 보통 0번이다.

## 메인 루프 밖의 작업 표시

멈춤이나 장치 끊김 때 "그 순간 다른 스레드는 무엇을 하고 있었나"에 답한다.

- 작업 스레드는 일 한 덩어리를 `BackgroundWork work("이름");`으로 감싼다. 이름은 문자열 리터럴이고 무슨 일인지만 적는다
  (파일 경로를 넣지 않는다).
- `BackgroundWork::Running`이 진행 중인 덩어리(이름·스레드·지난 ms)를 준다. 할당·잠금이 없어 크래시·멈춤 처리기에서 부를 수 있다.
  표는 동시에 32개까지다. 넘치는 덩어리는 표에서만 빠지고 알림은 간다.
- 끝난 모습은 셋: 성공, 실패(예외가 빠져나가거나 `Failed()`), 취소(`Cancelled()`).
- `IBackgroundWorkObserver`를 `BackgroundWorkObservation`으로 걸면 덩어리마다 시작과 끝(결과, 걸린 ms)을 작업 스레드에서 알린다.
  한 번에 하나만 걸 수 있다.
- 엔진이 표시하는 작업: `prepare images`, `read sound`, `stretch sound`, `stream sound in blocks`. Client도 같은 방법으로 표시한다.

## 던진 예외 세기 (시험 전용)

정상 실행은 C++ 예외를 던지지 않는다. `ThrownExceptionWatch`는 그것을 시험·smoke 실행에서 확인한다. 배포 실행은 만들지 않는다.

- 살아 있는 동안 이 실행 파일(엔진 포함)과 그 C++ 런타임이 던진 C++ 예외를 센다. 시스템 라이브러리(Media Foundation, WIC,
  그래픽 드라이버)가 안에서 던지고 스스로 잡는 것은 세지 않는다.
- 예외를 처리하지 않으므로 프로그램의 동작과 크래시 덤프는 그대로다.
- 다시 던지기(`throw;`, `std::rethrow_exception`: `std::future::get`이 씀)는 한 번 더 센다.
- 처음 16개는 스레드·형식 이름·`what()`·스택을 남긴다(`Records()`). 출력은 쓰는 쪽이 한다.
- 한 번에 하나만 만들 수 있다. 일부러 예외를 일으키는 시험 실행에는 만들지 않는다.

## 프로세스 전체 상태

엔진의 가변 상태는 그것을 쓰는 객체가 값 멤버로 소유하고 빌려준다. 정적 변수나 `thread_local`로 두지 않는다.
예외는 아래 셋이다. 운영체제가 문맥 인자 없이 아무 스레드에서나 부르는 처리기가 쓰므로 객체를 건네받을 길이 없다.

| 상태(`Platform.Win32/System/`) | 전역인 이유 |
| --- | --- |
| `CrashDumpService`의 상태(`CrashDump.cpp`) | 처리되지 않은 예외 필터와 종료 처리기가 읽는다. 크래시 원인 글은 대상 객체의 소멸자(빌림 검사)가 남긴다 |
| `BackgroundWork` 표(`BackgroundWork.cpp`) | 크래시·멈춤 처리기가 잠금 없이 읽는다 |
| `ThrownExceptionWatch`의 상태(`ThrownExceptionWatch.cpp`) | 벡터 예외 처리기가 할당·잠금 없이 쓴다 |

변하지 않는 정적 표와 운영체제 쪽 등록(Media Foundation 시작 참조)은 가변 상태가 아니므로 이 규칙 밖이다.

## GPU 크래시 덤프 (NVIDIA Aftermath)

`gpuCrashDumps`를 켜면 그래픽 드라이버가 남기는 덤프를 받는다. DRED는 "어느 그리기에서 멈췄나"까지만 말하고, 이 덤프는
드라이버가 본 장치 상태(시간 초과·페이지 폴트), 그때 돌던 셰이더, 프레임 안의 위치, 페이지 폴트 주소의 자원을 담는다.

켜지려면 셋이 모두 필요하다. 하나라도 없으면 꺼진 채 실행되고 시작 기록 `gpu crash dumps: off (이유)`가 이유를 말한다.

1. `/p:PhantomCoreAftermath=true`로 만든 엔진(기본 `false`). SDK 폴더(`include\GFSDK_Aftermath.h`가 든 곳)는
   `NSIGHT_AFTERMATH_SDK` 환경 변수나 `/p:AftermathRoot=`로 가리킨다. SDK는 NVIDIA 라이선스상 커밋하지 않는다.
2. 실행 파일 옆의 `GFSDK_Aftermath_Lib.x64.dll`(엔진은 링크하지 않고 실행 중에 연다).
3. NVIDIA 어댑터.

- 켜진 실행은 DRED를 켜지 않는다(NVIDIA가 함께 쓰는 것을 지원하지 않음). 꺼진 실행은 `graphicsDeviceRemovedData`가 그대로 적용된다.
- 프레임 안의 위치는 엔진이 남기는 표시로 읽는다: `frame: clear`, `frame: clear color`, `frame: clear depth`, `frame: client draws`,
  `frame: meshes`, `frame: visual 2D`, `frame: text`, `frame: end`, 글리프 복사 앞의 `text: glyph upload`, 그리기마다 `draw N`
  (프레임 그리기 기록의 `#N`, 1023번 뒤는 모두 `draw 1023+`).
- 장치가 끊기면 드라이버의 덤프를 길어도 8초 기다렸다가 보고서에 담는다. 파일로 쓰는 것은 Client의 일이다.
- GTX 10 세대(Pascal)는 NVIDIA 문서상 "제한된 정보"만 남는다.

| 보고서 필드 | 내용 |
| --- | --- |
| `gpuCrashDumpStatus` | 한 줄: `dump finished, 123456 bytes, device now: timeout, device in the dump: timeout` 또는 `off (이유)` |
| `gpuCrashDump` | 드라이버가 준 덤프 그대로. `.nv-gpudmp`로 저장하면 NVIDIA 도구가 연다 |
| `gpuCrashDumpJson` | 같은 덤프를 푼 JSON |
| `frameDraws`, `frameDrawData` | 프레임 그리기 기록: 마지막 여덟 프레임의 프레임·그리기마다 한 줄과 그 인스턴스 바이트 |

프레임 그리기 기록(`FrameDrawRecorder`, `D3D12Renderer` 소유)은 `gpuCrashDumps`를 요청한 실행에서만 남는다.

- 프레임 줄에는 그 프레임의 fence 값과 프레임을 시작할 때 GPU가 끝낸 fence 값이 있다. 앞이 더 크면 아직 끝나지 않은 프레임이다.
- `note:` 줄은 GPU 자원에 일어난 일(페이지 생성, 글리프 업로드, 이미지 텍스처 추가·교체, 칸 반납, 업로드 묶음 제출·해제)이다.
  줄의 위치가 일어난 순서다.

## 일부러 끊어 보기

| 설정 | 하는 일 |
| --- | --- |
| `removeGraphicsDeviceAfterRenderedFrames` | 그만큼 렌더한 뒤 장치를 제거한다. 끊김 경로 전체를 Release에서도 시험한다 |
| `hangGraphicsDeviceAfterRenderedFrames` | 그만큼 렌더한 뒤 GPU가 끝내지 못하는 그리기를 넣는다. 약 2초 뒤 장치가 `DXGI_ERROR_DEVICE_HUNG`으로 끊긴다 |

- 비었거나 0이면 하지 않는다. Client는 숨은 실행 인자에만 연결하고 사용자 설정 파일에는 두지 않는다.
- **`hang...`은 화면이 잠깐 꺼지고 GPU를 쓰는 다른 프로그램도 장치를 잃을 수 있으며, 60초 안에 다섯 번이면 Windows가 멈춘다.**
  자동 테스트는 쓰지 않는다. 사람이 그 실행을 요청했을 때만 쓴다(GPU 크래시 덤프 확인용).
- 멈춤과 크래시는 엔진 설정 없이 Client 코드로 일으킨다(Update에서 오래 자기, 예외 던지기).

검증(`PhantomCore.Collision.Tests`, [Testing](Testing.md)): `--device-loss`, `--graphics-options`, `--main-loop-watch`,
`--crash-dump`, `--background-work`, `--thrown-exceptions`.

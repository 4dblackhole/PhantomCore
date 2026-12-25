# 실행 중 창 크기 제어

`EngineServices::window`는 창의 지금 client 크기를 돌려주는 `IWindowSize`(`ClientSize()`)다. 크기가 필요한 곳은 그때 조회하고
사본을 두지 않는다(Initialize 때 사본은 해상도를 바꾼 뒤 낡는다). `OnResize`는 새 크기를 알린다. `SceneManager`는 Scene에
들어갈 때마다 `BeginScene` 다음에 지금 크기로 `OnResize`를 부른다. `Run`은 자기 창(`IWindowControl`이 `IWindowSize`를 상속)을
빌려 준다. 창 없는 실행과 시험은 `FixedWindowSize`를 쓴다: `SetClientSize(size)`로 바꾸고, 창처럼 이어서 `OnResize`를 부른다.
빈 크기는 시작할 때 계약 위반(`FailContract`), `SetClientSize`에서는 false이고 앞 크기를 지킨다.

`EngineServices::windowControl`은 `Run`이 소유하는 `IWindowControl`(`Engine/Platform.Win32/Window/WindowControl.h`)의
비소유 포인터다. Initialize부터 Shutdown 시작까지 게임 루프 스레드에서만 쓴다. 창이 없는 offscreen/test context에서는 nullptr일 수 있다.
게임별 옵션·파일 저장·복구 정책은 Client 소유다.

| 함수 | 계약 |
| --- | --- |
| `ClientSize()` | 게임 화면의 픽셀 크기(테두리 제외). 비지 않는다: 최소화되거나 client 영역이 0이 되면(아래 테두리를 제목 표시줄까지 끌어올림) 마지막 크기를 지키고 `OnResize`도 보내지 않는다 |
| `DisplayResolutions()` | 창이 있는 모니터가 지원하는 크기(주사율만 다른 것은 합침, 작은 것부터). Windows가 모니터를 설명하지 못하면 그 이유(`std::variant`의 문자열) |
| `SetClientSize(size)` | 1~16,384px(D3D12 texture 한도). 최대화된 창은 복원, Z 순서 유지, 숨김 실행을 보이게 하지 않음. 바꾸면 빈 값, 거절하면 이유(`std::optional<std::string>`)이고 앞 상태를 지킨다 |
| `Mode()` / `SetMode(mode)` | `WindowMode`. 바꿔도 client 크기는 그대로. 시작 값 `EngineConfig::windowMode`. 결과는 `SetClientSize`와 같다. 기본 구현(창 없는 실행)은 지금 모드만 받는다 |
| `MonitorSize()`, `Position()` | 모니터 크기(없으면 빈 값), client 영역 왼쪽 위의 모니터 기준 픽셀 위치 |
| `SetPosition(position)` | 위치를 기억하고 옮긴다. 시작 값 `EngineConfig::windowPosition`. 결과는 `SetClientSize`와 같다. 기본 구현은 빈 값(기본 자리)만 받는다 |
| `TakeUserMove()` | 사용자가 테두리 있는 창을 끌어 옮기기를 마치면 그 위치를 한 번 준다. 끌기가 끝난 순간의 위치다(가져갈 때 창이 최소화되었거나 다시 끄는 중이어도 같다). 그 위치는 기억된다. 저장은 Client의 일 |
| `RequestPointerShape(shape)` | 그 Update 동안만 client 영역의 포인터 모양(`PointerShape`: `Arrow`, `ResizeVertical`)을 요청한다. 아래 [포인터 모양](#포인터-모양) |

픽셀과 배율:

- 엔진은 첫 창을 만들기 전에 프로세스를 Per-Monitor V2 DPI 인식으로 둔다(`SetProcessDpiAwarenessContext`). 그래서 위 표의
  크기·위치는 모두 물리 픽셀이다. Windows 배율(예: 4K 모니터 150%)과 상관없이 `DisplayResolutions()`의 모드, `MonitorSize()`,
  작업 영역, client 크기가 같은 단위이고, Windows가 창을 늘리지 않으므로 화면이 흐리지 않다.
- 테두리는 창이 있는 모니터의 배율로 잡는다(`AdjustWindowRectExForDpi`). 다른 배율의 모니터로 옮기면(`WM_DPICHANGED`)
  client 픽셀 크기(게임 해상도)는 그대로이고 테두리만 새 배율을 따른다. 놓는 자리는 Windows가 권한 사각형의 왼쪽 위다.
  배율이 바뀌기 전에 Windows가 묻는 크기(`WM_GETDPISCALEDSIZE`, 끌어 옮기는 중 포함)도 같은 계산이라 끄는 제목 표시줄이 커서 아래에 남는다.
- 게임 화면의 글자·UI 크기는 Canvas가 창 높이로 정하므로 Windows 배율을 따로 쓰지 않는다.
- 매니페스트가 이미 DPI 인식을 정한 프로세스에서는 그 값을 바꾸지 않는다(두 번째 설정은 거부되고 아무것도 바꾸지 않음).

창을 놓는 규칙(크기·모드·위치 변경과 모니터 해상도 변경에 똑같이 적용):

- **모니터를 덮는 크기:** 모드·위치와 상관없이 테두리 없이 모니터 왼쪽 위에 놓아 화면을 채운다.
- **`Windowed`:** 테두리가 있다. 지금 위치에서 작업 영역 안에 들어가면 위치를 유지하고, 아니면 작업 영역 가운데로 옮긴다.
- **`Borderless`:** 게임 화면을 원래 크기로 모니터 가운데에 놓고 나머지는 검은 배경 창이 덮는다. 배경 창은 포커스를 받지 않고,
  누르면 게임 창으로 돌아가며, 게임 창이 숨거나 최소화되면 함께 숨는다.
- **기억한 위치:** 이후의 크기·모드 변경에도 적용된다. `std::nullopt`를 주면 잊고 모드의 기본 배치로 돌아간다.
  들어가지 않는 위치는 가장 가까운 들어가는 위치로 고친다(`Borderless`는 모니터 안, `Windowed`는 테두리 포함 작업 영역 안).

화면을 채울 때:

- 창이 혼자 모니터를 덮으면 Windows가 합성을 건너뛰는데, 엔진은 그 상태를 쓰지 않는다. client 영역 오른쪽 아래 1픽셀에
  입력을 받지 않는 검은 자식 창(composition pin)을 두어 합성을 유지한다. 그래서 창 모드처럼 표시되고(찢어지지 않음) 루프도 기다리지 않는다.
- 찢어짐 허용을 빼는 방법은 쓰지 않는다(합성을 건너뛴 상태에서 빼면 렌더와 Update가 화면 주사율에 묶인다). 시험용
  `allowTearing=false`로만 뺀다([그래픽 장치 시험 설정](EngineDiagnostics.md#그래픽-장치-시험-설정)).

그 밖:

- 다른 프로그램의 창이 앞에 오면 입력을 비우고 마우스 캡처를 풀며 Render를 줄인다
  ([렌더 스케줄](EngineOverview.md#5-시간입력렌더-스케줄)). 배경 창을 누르면 게임 창이 앞에 오므로 제한도 풀린다.
- 크기 변경은 다음 `Run` 루프에서 `renderer.Resize` → `Client.OnResize` 순으로 전달된다. 옵션 콜백 안에서 Scene에 재진입하거나
  GPU 자원을 바꾸지 않는다.

## 세션 종료

Windows가 세션을 끝낼 때(종료·다시 시작·로그오프) Client가 저장할 기회를 준다.

- `WM_QUERYENDSESSION`은 처리하지 않는다. Windows가 바로 동의하므로 창이 종료를 막거나 늦추지 않는다.
- `WM_ENDSESSION`의 wParam이 TRUE면 창이 메시지에 답하기 전에 `IGameClient::OnSessionEnding()`을 부른다. 돌아온 뒤에는
  Windows가 `Shutdown` 없이 언제든 프로세스를 끝낼 수 있다. FALSE(종료가 취소됨)면 아무것도 부르지 않는다.
- main loop가 도는 동안에만, 그 스레드에서 부른다. `Initialize` 중과 loop가 끝난 뒤에는 부르지 않는다.
- 메시지 처리 안에서 부르므로 `Update`·`Render`가 대화 상자를 기다리는 중이거나 창을 끄는 중일 수 있다. Client는 저장만 하고
  Scene·renderer·오디오·창을 건드리지 않는다. Windows가 주는 시간(약 5초) 안에 돌아온다.
- loop는 그대로 이어지고 다시 불릴 수 있다. 기본 구현은 아무것도 하지 않는다.

## 포인터 모양

- 요청은 그 Update에만 유효하다. `Run`은 Client `Update`가 돌아오면 마지막 요청을 보이고, 요청이 없던 Update 뒤에는 `Arrow`로 돌아간다.
  그래서 hover가 끝나거나 Scene이 나가도 모양이 남지 않는다. 모양을 유지하려면 Update마다 요청한다.
- 한 Update에 여러 번 요청하면 마지막 요청이 이긴다.
- 모양은 client 영역에만 쓴다. 테두리·제목 표시줄은 Windows 커서를 그대로 쓴다.
- Windows는 포인터가 움직일 때만 커서를 묻는다(`WM_SETCURSOR`). 그래서 모양이 바뀌는 Update에 포인터가 client 영역 위에 있으면
  (앞에 다른 창이 없을 때) 바로 바꾼다.
- 오른쪽 버튼 시점 조작이 마우스를 잡은 동안에는 요청과 상관없이 포인터를 숨긴다.
- 창이 없는 offscreen/test 구현은 요청을 무시한다(`IWindowControl`의 기본 구현).

## 글자 입력

글자 입력칸은 엔진이 그린다([키보드 포커스와 입력칸](Visual2DArchitecture.md#키보드-포커스와-입력칸)). 창은 글자·IME 메시지를
`InputState::TextEvents()`로 넘기고, `ITextInputHost`로 IME를 붙이고 떼며 후보창 위치와 클립보드를 맡는다
([입력](EngineOverview.md#5-시간입력렌더-스케줄)). 네이티브 편집 컨트롤은 없다.

## 검증

`PhantomCore.Collision.Tests.exe --window-control`(숨김 D3D12/NoSound 실행): 크기 변경과 거부, 모드별 테두리·위치, 화면 채움과
composition pin, 위치 지정·되돌림·잊기·끌어 옮김, 지원 크기 중복 제거, 지연된 `OnResize`, Per-Monitor V2 인식과
`MonitorSize()`가 모니터 모드와 같음, 포인터 모양(Update 뒤에 보임, 마지막 요청이 이김, 요청 없는 Update 뒤 `Arrow`, 테두리는 Windows 커서, 1,000번 바꾸기), `WM_GETDPISCALEDSIZE`와 `WM_DPICHANGED`가 client 크기에 새 배율의 테두리를 더한 크기를 내고 권한 자리에 놓음(시험이 보낸 메시지라 창의 실제 배율은 그대로다. 실제 배율 변경은 사람이 본다).

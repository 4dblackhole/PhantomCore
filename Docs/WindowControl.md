# 실행 중 창 크기 제어

`EngineServices::windowControl`은 `Run`이 소유하는 `IWindowControl`(`Engine/Platform.Win32/Window/WindowControl.h`)의
비소유 포인터다. Initialize부터 Shutdown 시작까지 게임 루프 스레드에서만 쓴다. 창이 없는 offscreen/test context에서는 nullptr일 수 있다.
게임별 옵션·파일 저장·복구 정책은 Client 소유다.

| 함수 | 계약 |
| --- | --- |
| `ClientSize()` | 게임 화면의 픽셀 크기(테두리 제외) |
| `DisplayResolutions()` | 창이 있는 모니터가 지원하는 크기(주사율만 다른 것은 합침). 장치 조회 오류는 예외 |
| `SetClientSize(size, error)` | 1~16,384px(D3D12 texture 한도). 최대화된 창은 복원, Z 순서 유지, 숨김 실행을 보이게 하지 않음. 실패하면 false와 문구 |
| `Mode()` / `SetMode` | `WindowMode`. 바꿔도 client 크기는 그대로. 시작 값 `EngineConfig::windowMode` |
| `MonitorSize()`, `Position()` | 모니터 크기(없으면 빈 값), client 영역 왼쪽 위의 모니터 기준 픽셀 위치 |
| `SetPosition(position, error)` | 위치를 기억하고 옮긴다. 시작 값 `EngineConfig::windowPosition` |
| `TakeUserMove()` | 사용자가 테두리 있는 창을 끌어 옮기기를 마치면 그 위치를 한 번 준다. 그 위치는 기억된다. 저장은 Client의 일 |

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

## Unicode 텍스트 입력

엔진이 직접 그리는 입력칸은 [키보드 포커스와 입력칸](Visual2DArchitecture.md#키보드-포커스와-입력칸)이다. 아래 네이티브 EDIT는
그 입력칸으로 옮기는 동안 남겨 둔다.

`CreateTextInput()`은 호출자가 `unique_ptr<ITextInput>`(`Engine/Platform.Win32/Input/TextInput.h`)으로 소유하는 단일 행 Unicode
편집기를 만든다. Win32 창은 네이티브 EDIT를 주고, 지원하지 않는 context는 nullptr을 준다. 부모 창보다 먼저, 창 스레드에서 해제한다.

- `SetBounds`는 client 영역 왼쪽 위 원점의 픽셀 좌표, `SetFont` 높이도 픽셀, `SetColors`는 0xRRGGBB다.
- `SetBounds`·`SetFont`·`SetColors`·`SetVisible`·`SetText`는 값이 바뀌지 않았으면 네이티브 창에 요청을 보내지 않는다.
  View가 Update마다 같은 값으로 불러도 된다.
- `TakeText()`는 바뀐 확정 문자열만 준다(바뀌지 않았으면 빈 `std::optional`).
- 조합 밖의 Enter/Escape는 `TakeSubmit`/`TakeCancel`에서 한 번 소비한다. 조합 중의 Enter/Escape는 알리지 않는다.
- 안내 문구는 빈 편집기에 포커스가 없을 때 보인다. common-controls v6 manifest가 없는 실행 파일에서도 그린다.
- 숨기면 포커스와 대기 명령을 놓는다.
- IME 조합·후보창, 커서·선택, 삭제, 클립보드는 OS가 처리한다. 앱 전체의 native 테마를 바꾸지 않는다.
- 편집 중 게임 단축키를 막는 것은 Client 책임이다. Raw Input 이벤트·판정 시각 경로는 그대로다.

## 검증

`PhantomCore.Collision.Tests.exe --window-control`(숨김 D3D12/NoSound 실행): 크기 변경과 거부, 모드별 테두리·위치, 화면 채움과
composition pin, 위치 지정·되돌림·잊기·끌어 옮김, 지원 크기 중복 제거, 지연된 `OnResize`, 텍스트 입력(Unicode/서로게이트,
조합 중 보류, 명령 1회 소비, 안내 문구 픽셀, 숨김, handle 해제). 실제 IME 후보 선택과 클립보드 조작은 사람이 확인한다.

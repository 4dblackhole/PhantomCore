# Visual2D 스프라이트·위젯 통합 구조

Visual2D는 Sprite와 위젯을 같은 노드·Transform·입력·그리기 경로로 다룬다. 이 문서는 노드 모델, 좌표, 입력, 그리기 순서를 소유한다.
GPU 자원·배치는 [Visual2DPerformanceAndOwnership.md](Visual2DPerformanceAndOwnership.md),
렌더러 수명·이미지·쓰는 법은 [Visual2DRendererLifecycle.md](Visual2DRendererLifecycle.md)에 있다.

## 책임과 프로젝트 경계

- `Engine/Core/Visual2D`: 노드, 컴포넌트, Canvas, 입력, Surface, 위젯 팩토리, `ScreenVisual2DManager`(backend-neutral).
- `Engine/Graphics.D3D12/Visual2D`: 공개 계약 `Visual2DRenderSystem`과 내부 D3D12 구현.
- 위젯 상속 계층은 없다. `Visual2DNode`는 컴포넌트 컨테이너이고, 팩토리(`CreateSprite`, `CreateButton`,
  `CreateDropdown` 등)는 자주 쓰는 조합을 만든다. 예: Button = Sprite + Collider + PointerReceiver + Text + ButtonBehavior.
- 컴포넌트는 `AddComponent<T>`, `GetComponent<T>`, `RemoveComponent<T>`로 실행 중 바꾼다.

## Update 중 트리 변경과 콜백 오류

Update는 노드의 컴포넌트 목록을 먼저, 자식 목록을 나중에 방문한다.

- 추가: 그 목록의 순회가 시작되기 전에 넣은 항목은 이번 Update에, 시작된 뒤 넣은 항목은 다음 Update에 방문한다.
- 삭제: 지운 노드·컴포넌트는 `FindNode`/`GetComponent`와 남은 순회에서 즉시 빠진다. 실제 파괴는 같은 Canvas의 Update가
  끝날 때(예외로 끝날 때 포함)까지 미룬다. 콜백이 자기 자신·형제·조상을 지워도 된다.
  지운 조상의 남은 컴포넌트와 자손은 방문하지 않는다.
- `Visual2DInputRouter::Process`도 같은 지연 파괴 범위를 연다. pointer handler가 지운 노드는 `Process`가 끝날 때 파괴되고,
  남은 컴포넌트와 이어지는 단계(release 뒤 click 등)는 그 노드를 건너뛴다.
- Update와 `Process` 밖에서 지우면 즉시 파괴한다.
- 콜백에서 같은 Canvas의 Update를 다시 부르면 `std::logic_error`다. pointer handler에서 부른 Update는 `Process`의 범위에 합쳐진다.
- Canvas는 진행 중인 Update와 `Process`보다 오래 살아야 한다.
- `CustomCollider2DComponent`의 `HitTestHandler`가 던진 예외는 `HitTest`와 Router가 호출자에게 전달한다.
  실패한 hit test는 캐시하지 않는다. 사각형·원 Collider는 `noexcept`다.

검증: [Visual2DUpdateTests](../Tests/Collision/Visual2DUpdateTests.cpp),
[CollisionTests](../Tests/Collision/CollisionTests.cpp)([Testing.md](Testing.md)).

## Transform과 소유권

- Canvas의 노드 트리가 노드의 유일한 소유자다. 노드는 `TransformNode`를 값으로 소유하고 Transform 사이의 연결은 비소유다.
- 노드 위치는 부모(또는 앵커)에서 Pivot까지의 거리다. `Transform 좌하단 = 노드 위치 - 정규화 pivot × 노드 크기`.
- 회전·크기·위치와 부모 Transform은 Sprite, 글자, 충돌 영역에 똑같이 적용된다. 회전한 노드의 표시와 hit box가 일치한다.
- `NodeId`는 범위마다 하나인 `NodeIdSource`가 1부터 나눠 주고 다시 쓰지 않는다. 0은 노드 없음이다.
  - `ScreenVisual2DManager`의 Canvas끼리는 ID가 겹치지 않는다. `Action::source`와 Router의 hovered·captured ID를
    Canvas를 가리지 않고 비교해도 된다.
  - 직접 만든 Canvas(`Visual2DCanvas canvas;`, `WorldSpaceVisual2DCanvas`)의 ID는 그 Canvas 안에서만 유일하다.
  - `AddChild`에 넘기는 노드는 부모의 원본으로 만든다(`std::make_unique<Visual2DNode>(parent.NodeIds(), "이름")`).
    다른 원본의 노드는 계약 위반(`FailContract`)이다.

## 중앙 원점 Y-up 좌표와 9개 앵커

- 기본 Canvas는 1280×720 기준 `CanvasScaleMode::FixedHeight`다. 논리 높이는 720으로 고정이고
  `pixelScale = viewportHeight / 720`, `logicalWidth = viewportWidth / pixelScale`이다.
  100 논리 단위는 720p에서 100 px, 1080p에서 150 px다.
- 논리 원점은 정중앙, `+X`는 오른쪽, `+Y`는 위쪽이다. 좌상단 픽셀 원점을 쓰는 것은 Win32 마우스 위치와
  `SubmitScreen`의 `screenOrigin`뿐이다([Canvas 크기와 화면 원점](Visual2DPerformanceAndOwnership.md#canvas-크기와-화면-원점)).
- 크기가 고정되어야 하는 Canvas(render texture, 월드 표면, 독립 패널)는 `CanvasScaleMode::Fixed`를 쓴다.
- Canvas는 그리기와 hit test를 하지 않는 앵커 노드 9개(`TopLeft` … `Center` … `BottomRight`)를 항상 소유한다.
- `CreateNode(anchor)`로 만든 노드의 기본 Pivot은 그 앵커 쪽 모서리다(`BottomRight`는 `(1,0)`, `TopLeft`는 `(0,1)`).
  `BottomRight`에서 `SetBounds({-20, 20, w, h})`는 화면비와 무관하게 우측·하단에서 20 단위 안쪽이다.

## 입력과 Z-Order

- `Visual2DInputRouter`는 Canvas hit test 결과를 enter, leave, press, move, release, click, wheel, dwell 이벤트로 바꾼다.
- 누른 노드는 release까지 capture된다. 드래그가 영역 밖에서도 이어진다.
- 한 `Process`에 release와 press가 함께 오면(Update 하나가 둘 사이보다 길 때) 앞선 `Process`부터 눌려 있던 capture를 먼저
  끝낸다(move, release, 그 노드 위면 click). 그 뒤 press를 보내고, 버튼이 아직 눌려 있으면(`leftButtonDown`) 새 capture는 다음
  release까지 남는다.
- 숨기거나 끈 노드는 hover를 잃는다. 다시 보이고 켜진 뒤 포인터 밑에서 hit되면 leave와 enter를 다시 받는다.
- Router는 hover와 capture 상태를 가지므로 Canvas마다 하나를 둔다. Canvas를 지우기 전에 `Reset(canvas)`한다.
- 같은 포인터 스냅샷이 되풀이되면 hit test와 move 이벤트를 생략한다. 포인터가 멈춘 동안 상호작용 노드를 옮기거나
  크기를 바꿨으면 `InvalidateHitTest()`를 부른다.
- dwell은 포인터가 항목에 정한 시간만큼 머문 것이다. 항목은 노드이고 그 안의 노드 위도 같은 항목이다.
  - 등록: 컴포넌트가 `DwellSeconds()`로 시간을 준다. `PointerReceiverComponent`는 `SetDwellSeconds(초)`다. 시간은 게임이 정하고
    엔진에는 기본값이 없다. 시간을 준 컴포넌트만 `OnPointerDwell`(처리기에는 `PointerEvent::Dwell`)을 받는다.
  - 머무는 동안 한 번 받는다. 프레임이 길게 끊겨도 한 번이다. 부모와 자식, 한 노드의 컴포넌트 여럿이 저마다 자기 시간에 받고,
    한꺼번에 되면 안쪽부터다.
  - 항목 안에서 움직이기, 누르기, 휠은 시간을 끊지 않는다. 나가기(창 밖 포함), 가리킨 노드가 숨거나 꺼짐, `Reset`은 끊는다.
  - 0 이하는 포인터가 들어온 `Process`에서 받는다. 머무는 중에 시간을 바꾸면 다음 hit test부터 쓴다(뜻은 `DwellSeconds` 선언).
  - 시간은 Router가 `PointerInput::elapsedSeconds`를 더해 잰다. 이 값을 주지 않는 Router에서는 0 이하로 정한 것 말고는
    dwell이 오지 않고 툴팁도 뜨지 않는다.
- 각 부모는 stacking context 하나다. 형제는 `ZIndex` 오름차순, 같은 값은 삽입 순서로 그린다. hit test는 그 역순이다.
- Canvas 사이의 순서는 [두 단계 Z-Order](Visual2DPerformanceAndOwnership.md#두-단계-z-order)에 있다.
- `PressedInLastProcess()`와 `LastPressedNode()`는 마지막 `Process`의 왼쪽 누르기와 그 누르기가 맞힌 노드다.
- 휠은 포인터 아래 노드에 가고 조상으로 올라간다. 컴포넌트가 `UsesWheel()`을 참으로 돌려주는 첫 노드에서 멈춘다.
  - 휠을 직접 쓰는 컨트롤(슬라이더 등)은 참을 돌려줘 거기서 멈춘다. 둘러싼 스크롤 영역은 움직이지 않는다.
  - 버튼·줄·스위치처럼 휠을 쓰지 않는 컨트롤은 거짓이라, 그 위에서 굴려도 둘러싼 스크롤 영역이 스크롤된다.
  - 스크롤 영역은 스크롤할 수 있는 동안 참이다. 끝에 닿아도 참이라 바깥 스크롤 영역으로 넘기지 않는다.
    내용이 다 보여 스크롤할 수 없으면 거짓이라 바깥으로 올라간다.
  - 올라가는 길의 노드는 모두 `OnPointerWheel`을 받는다(쓰지 않는 노드도 받기만 한다).
  - `PointerReceiverComponent`는 휠 처리기(`wheelHandler`)를 달면 휠을 쓰고(참), 없으면 휠을 일반 처리기에 주고 위로 보낸다.
- 눌림이 끝나면(놓기, 라우터 `Reset`, 노드나 그 조상의 숨김·비활성, `EndPresses`) 노드의 모든 컴포넌트가 `OnPressEnded()`를
  받는다. 끌기를 붙잡는 컴포넌트(스크롤바, 끌어 스크롤하는 영역, 슬라이더, 숫자 상자)는 여기서 끝내고 값을 그 자리에서 되돌린다.
  한 곳(`SetPressed`)에서 부르므로 끝나는 길마다 같다. 숨김·비활성·`EndPresses`는 하위 트리 전체의 눌림을 끝낸다(닫히는 판).

## 키보드 포커스와 입력칸

`Visual2DKeyboardRouter`가 Scene의 키보드 포커스를 소유한다. 포커스는 노드 하나다(Canvas 포인터 + `NodeId`).
Scene이 값 멤버로 하나 두고, Update마다 포인터 router의 `Process` 뒤에 한 번 부른다. 플레이 Scene은 두지 않는다.

```cpp
pointer.Process(canvas, pointerInput);
const KeyboardCanvas canvases[]{{&canvas, &pointer, screenOrigin}};
const KeyboardResult keys = keyboard.Process(canvases, {input.TextEvents(), services.textInput});
if (WasKeyPressed(key) && !keys.Captures(key)) HandleSceneShortcut(key);   // Raw keys
for (const Action& action : canvas.TakeActions()) ...  // TextChanged, TextSubmitted, TextCanceled, FocusChanged
```

| 상황 | 동작 |
| --- | --- |
| 포커스를 받는 노드(또는 그 안) 누르기 | 그 노드 포커스. 앞 노드는 조합을 확정하고 잃는다 |
| 그 밖 누르기 | 확정하고 포커스 해제. 그 누르기는 아래 컨트롤에도 간다 |
| 노드 삭제 | 포커스 해제, 조합은 노드와 함께 사라짐 |
| 노드·조상 숨김, 비활성 | 포커스 해제, 조합 버림 |
| 창 비활성 | 입력칸이 조합을 확정하고 커서를 숨김. 포커스는 유지 |
| Tab | 아무 일도 하지 않는다 |

- 포커스를 받으면 호스트를 `Activate`, 마지막 포커스를 잃으면 `Deactivate`한다. 노드 사이 이동은 호스트를 켠 채 둔다.
  router 소멸자도 포커스가 있으면 `Deactivate`한다(Canvas는 만지지 않는다).
- `captured`는 Process 시작 때 포커스가 있었거나 이번에 생겼으면 참이다. 한 번의 Escape가 "입력칸 나가기"와
  "패널 닫기"로 두 번 쓰이지 않는다.
- Scene은 키마다 `Captures(key)`를 묻는다. F1~F24는 늘 Scene의 것이다. 검색칸은 화면 키(Enter, Escape, ←→↑↓)도
  Scene에 남긴다(`leavesScreenKeys`).
- 포커스 노드의 Canvas는 포커스 동안 살아 있어야 한다. Canvas를 지우기 전에 `Reset()`(조합 버림)한다.
  `Focus(canvas, node, host)`·`Blur()`(확정)는 Client가 직접 포커스를 옮길 때 쓴다.
- 컴포넌트 콜백: `AcceptsKeyboardFocus`, `OnKeyboardFocusGained`, `OnKeyboardFocusLost(commitComposition)`,
  `OnKeyboardTurn`(Process마다 이벤트 전에 한 번), `OnTextInput`, `LeavesScreenKeys`(이벤트 뒤에 한 번). `KeyboardContext`(호스트, Canvas의 창 배치,
  `releaseFocus`)는 Process 스택에만 산다.
- 액션: `TextChanged`(확정 글이 바뀜), `TextSubmitted`(Enter, 포커스 유지; `SetSubmitReleasesFocus(true)`면 포커스 해제), `TextCanceled`(조합 없는 Escape, 포커스 해제),
  `FocusChanged{gained}`(router가 낸다).

입력칸은 `CreateTextField(parent, bounds, TextFieldStyle, TextFieldRules)`다. Sprite 틀 + 사각 collider + `TextFieldComponent`.
컴포넌트는 clip한 자식 하나에 선택 면·글·안내 글·조합 밑줄(전체는 얇게, 변환 대상은 굵게)·커서를 노드로 둔다.

- 편집 상태와 규칙은 `Engine/Core/Text`의 순수 `TextEditBuffer`다(확정 글, caret·anchor, IME 조합, `TextFieldRules`).
  키 → 명령은 `FindTextEditOperation` 표다. 클립보드는 호스트로 읽고 결과 값으로 쓴다.
- 키: ←→(Shift 확장, Ctrl 단어), Home/End, Backspace/Delete(Ctrl 단어), Ctrl+A/C/X/V, Shift+Delete, Ctrl·Shift+Insert, Enter, Escape.
  우클릭 메뉴는 없다.
- 단어 경계는 글자·숫자(한글·가나·한자 포함) / 공백 / 문장부호가 바뀌는 곳이다. Ctrl+←→는 공백을 먼저 건너뛴다.
- 커서는 렌더러가 게시한 caret stop(클러스터 경계)으로만 움직인다. stop이 없으면 코드 포인트 경계다.
- 검색칸(`SetSearchBox(true)`)은 화면이 포커스를 늘 두고 자기 키를 함께 쓰는 입력칸이다.
  - 커서는 늘 글 끝이다. ←→·Home·End는 커서를 옮기지 않고, 누르기·끌기·더블클릭은 커서를 놓거나 선택하지 않는다
    (누르기는 조합만 확정한다). Ctrl+A·붙여넣기·Ctrl+Backspace 같은 편집 키는 그대로다.
  - Enter·Escape는 액션을 내지 않고 포커스를 유지한다. 방향키와 함께 Scene의 키다. 그 Update에 IME가 조합했으면
    (조합 중이었거나, 조합을 시작·확정·취소했으면) 그 Update의 화면 키는 IME의 것이다.
  - 빈 글이면 포커스가 있어도 안내 글을 보인다.
- 끌어서 바꾸는 숫자는 입력칸이 아니라 [숫자 상자](#버튼스위치탭슬라이더숫자-상자)다.
- 컴포넌트는 `OnKeyboardTurn`에서도 `releaseFocus`로 포커스를 놓을 수 있다. `ReleaseFocus()`는 화면이 다른 키보드 편집을
  시작할 때 다음 키보드 차례에 포커스를 놓게 한다. 서로게이트 쌍은 쪼개지 않는다.
- 붙여넣기는 줄바꿈·탭·제어 문자를 지우고(공백으로 바꾸지 않음), 허용 글자(`allowedCharacters`)에 없는 글자가 있으면
  통째로 거부하고, `maxLength`까지 자른다. 조합 확정이 `maxLength`를 넘으면 넘는 부분을 버린다.
  `maxLength`는 `MaximumDrawnTextUnits`(1,000 UTF-16) 이하다.
- 조합 중 포커스 잃음·클릭·창 비활성은 조합을 확정하고 IME 쪽 조합은 취소한다. 노드 숨김은 버린다.
- 마우스: 누르기 = 커서 놓기, 끌기 = 선택(칸 밖이면 그쪽 끝까지, 커서를 따라 스크롤), 더블클릭 = 단어 선택.
  Shift+클릭 확장은 없다(포인터 이벤트에 modifier가 없다).
- 글을 바꾼 직후 그 글의 stop이 게시될 때까지(보통 한 프레임) 커서·선택·밑줄을 숨긴다.
- 커서 깜빡임과 더블클릭 시간·거리는 호스트의 사용자 설정, 없으면 `DefaultCaretBlinkSeconds`(0.53초)다.
- 안내 글은 비었고 포커스가 없을 때만 보인다.
- 보이는 글(조합 포함)과 안내 글의 글꼴은 `TextFieldStyle::text.fonts`(`TextFontSet`)가 그 글마다 고른다.
  틀 색은 `frame`(`StateColors`), 포커스 중에는 `frame.focused`(비면 보통 색)다.
- IME 후보창 위치는 커서 사각형을 `Visual2DCanvas::MapToScreen`(`MapScreenPointer`의 역)으로 창 픽셀로 바꿔
  `SetCompositionArea`로 알린다. 바뀔 때만 보낸다.
- 오른쪽에서 왼쪽 글, 여러 줄, 되돌리기, 화면 낭독기는 지원하지 않는다.

## 컨트롤 공통

엔진 컨트롤은 `Engine/Core/Visual2D/Controls/`에 컨트롤마다 파일 하나(헤더에 팩토리 `Create<이름>`)로 둔다.

- 공개면은 스타일(값), 값 읽기·쓰기, 액션 셋뿐이다. 자식 노드·이름·패킷은 비공개라 게임이 칠하거나 찾지 않는다.
- 상태는 `ControlState`(보통·hover·눌림·포커스·비활성, 우선은 비활성 > 눌림 > 포커스 > hover)와 `ControlStateOf(node, focused)`.
- 상태별 색·그림은 `StateColors`(Sprite의 `VisualStyle` + `focused`). `Fixed(state)`는 한 상태로 칠한 Sprite 스타일이다.
- 컨트롤의 칠할 부분(버튼 틀·밑줄, 슬라이더 레일·채움·손잡이)은 `ControlFill`(상태별 색·그림 + `ImageSlices` + 모서리)을 받는다.
  그 상태에 그림이 있으면 그림에 그 상태의 색을 곱해 그리고(흰색이면 그대로), 없으면 그 색으로 채운다. 상태 그림이 없으면 보통
  그림을 쓴다. `PaintFill(node, fill)`은 노드 자신의 상태로, `PaintFill(node, fill, state)`는 컨트롤의 상태로 칠한다.
  기운 끝·둥근 끝 같은 모양은 코드가 그리지 않고 그림이 정한다. 누름 영역은 노드의 사각형이다.
- 글 모양은 `ControlTextStyle`(`TextFontSet`·크기·굵기·색). `TextFontSet`은 기본 글꼴과 "이 범위의 코드 포인트가 하나라도
  있으면 이 글꼴" 규칙 목록인 값이다. 글 하나에 글꼴 하나를 고르고 함수를 넘기지 않는다.
- 액션 낱말은 고정이다: `Clicked`, `ValueChanged`/`ValueCommitted`, `SelectionChanged`, `TextChanged`/`TextSubmitted`/
  `TextCanceled`/`FocusChanged`, `Dismissed`. 새 컨트롤은 이 중에서 고르고 종류를 늘리지 않는다. 값은 `action.source`의
  컨트롤에서 읽는다.

### 스크롤 영역과 스크롤바

- `ScrollViewComponent`(`CreateScrollView`)가 스크롤 위치의 유일한 주인이다: 범위, 휠, clip. 내용 노드(`Content()`)는 영역과
  같은 크기이고 위치만큼 움직인다(세로는 위로, 가로는 왼쪽으로). 내용의 자식은 내용 노드의 Y-up 좌표에 둔다.
  clip은 내용 노드에 걸린다(영역 크기). 영역 노드의 다른 자식(영역 옆의 스크롤바)은 잘리지 않는다.
- 범위 = 내용 길이 - 보는 길이(기본은 노드 크기, `SetViewportLength`로 바꿈). 위치는 늘 범위 안이다. 내용이 줄면 위치가
  범위로 돌아온다.
- `ScrollToShow(begin, end)`: 시작이 위(앞)에 가려 있으면 시작을 맞추고, 아니면 끝이 넘칠 때 끝을 맞춘다.
  영역보다 긴 범위의 시작이 보이면 끝을 맞춘다.
- `SetDragScrolls(true)`이면 영역 자체(안의 컨트롤이 아닌 빈 곳)를 왼쪽 버튼으로 눌러 끌 때 내용이 포인터를 따라 움직인다.
  기본은 꺼져 있다.
- `SetOffset`·`ScrollBy`·`ScrollToShow`는 움직였는지를 돌려준다. `Revision()`은 위치·내용·보는 길이가 바뀔 때마다 바뀐다
  (보이는 줄만 만드는 목록은 이것을 보고 줄을 다시 고른다).
- 휠은 `WheelStep`(휠 1단위의 내용 단위)만큼, 앞으로 굴리면 처음 쪽으로 움직인다. 스크롤할 수 없으면 휠을 쓰지 않는다.
- `ScrollbarComponent`(`CreateScrollbar(scrollView, rail, style)`)는 그 스크롤 영역의 자식이고 위치를 읽고 끌기로 바꾼다.
  스크롤할 것이 없으면 레일과 막대를 숨기고 누르기도 받지 않는다.
- 막대 길이 = 레일 길이 × 보는 길이 / 내용 길이(최소 `minimumThumbLength`). 막대를 누르면 잡은 자리를 지키고, 레일을 누르면
  막대 가운데가 포인터로 온다. 끌기는 놓을 때까지(띠 밖에서도) 따라간다. 끄는 중 내용 길이가 바뀌면 다음 Update에서 마지막 포인터 위치로 새 범위의 위치를 다시 잡는다. 휠로 막대가 쉬는 포인터 밑을 지나가면 hover 색도 바뀐다. 숨은 막대는 범위나 크기가 바뀔 때만 다시 배치한다.
- `ScrollbarStyle`: 레일 색, 막대 `StateColors`(보통·hover·눌림), 띠 두께 중 그리는 비율(`barRatio`), 최소 막대 길이.

### 겹침 층

`Visual2DOverlayLayer`(`canvas.Overlays()`)는 Canvas가 소유하고 트리보다 위에 그리며 먼저 hit test한다. 컨트롤 종류를 모른다.

- `Open(owner, content, policy)`: 내용 노드를 층이 소유하고 연 쪽은 `OverlayId`만 든다. 내용 좌표는 Canvas 좌표(가운데 원점,
  Y-up)다. 주인 노드가 트리에서 사라지면, `kept`가 아닌 내용은 주인이 숨어도(조상 포함) 다음 Canvas Update에 스스로 닫힌다.
  `Close`·`CloseTier`는 그 자리에서 이 정리도 한다(닫힌 대화상자 안에서 연 목록이 바로 닫힘). 주인은 노드가 트리에서
  빠질 때(`NodeIdSource::Removals()`가 바뀔 때)만 다시 찾는다. 내용이 곧 주인이면(대화상자) 찾지 않는다.
- `CanOpen()`: Canvas에 붙은 층인지. `SetResizeHandler(id, handler)`: Canvas 크기가 바뀐 뒤 부른다(대화상자 재배치).
  handler는 연 쪽의 것이고, 연 쪽이 그 수명 안에 내용을 지운다.
- `wheelPassesThrough`: 막이 휠을 받지 않고 막 아래에서 다시 찾은 노드로 보낸다(`PassesWheel()`, 라우터가 그 막을 건너
  hit test). 내용은 남는다.
- `kept` 내용(대화상자)은 층이 계속 가진다: `Close`·`CloseAll`·`CloseTier`·바깥 누르기는 숨기기만 하고(눌림이 끝남),
  `Show`가 그 단의 맨 위로 다시 보인다. 내용 노드도 함께 숨고 보이므로 그 보임이 열림 상태다. `Remove`나 주인이 트리에서
  빠질 때만 없어진다. 연 쪽은 그 안의 노드 포인터를 계속 쓸 수 있다.
- 층이 자기 이유로 `kept` 내용을 닫으면(`CloseAll`, `CloseTier`, `exclusiveInTier`, `Dismisses`) 열려 있던 것만 주인이
  `Dismissed`를 낸다. 연 쪽의 `Close`는 내지 않는다.
- `CloseTier(tier)`: 한 단의 열린 내용을 닫는다(경고가 뜰 때 목록·메뉴·힌트).
- `OverlayPolicy`(값): 단(`Modal` < `Popup` < `Hint`, 단 안에서는 나중 것이 위), 바깥 누르기 `OutsidePress`(`PassesThrough`
  아래로 감, `Blocked` Canvas 전체 막이 받음, `Dismisses` 막이 누르기·휠을 받고 닫히며 주인이 `Dismissed`를 냄), `exclusiveInTier`(같은 단의 다른
  내용을 `Dismissed`로 닫음), `confinesKeyboard`(가장 위의 그런 내용 안에만 키보드 포커스).
- 키보드 라우터는 `KeyboardScope()`만 본다: 가두는 내용이 열리면 밖의 포커스를 놓고 밖의 칸에는 주지 않는다.
  가두는 내용의 맨 위 노드가 포커스를 받으면(열린 목록) 그 Canvas에 포커스가 없을 때 라우터가 그 노드에 준다.
- 목록·메뉴가 키보드를 가둔 동안(`KeyboardHeldBy(OverlayTier::Popup)`) 키와 휠은 그 내용의 것이다. Scene은 Update를 멈추지
  않고 자기 처리기에는 `InputState::WithoutKeysOrWheel()`(키 눌림·뗌, 키 이벤트, 글자 이벤트, 휠을 뺀 복사본)을 준다. 라우터에는
  원래 입력을 준다. 대화상자(`Modal` 단)가 가둔 동안에는 그 대화상자를 다루는 Scene 처리기가 키와 휠을 그대로 받는다.
- 포커스를 받은 노드가 IME로 글을 조합하면(`ComposesText()`, 입력칸·검색이 있는 드롭다운 목록) 라우터는 호스트의 `Activate()`를,
  아니면(메뉴) `ActivateKeys()`(IME 없이 키·글자만 기록)를 부른다.
- 컨트롤은 포인터 이벤트의 `overlays`(그 Canvas의 층, 콜백 동안 빌림)로 연다. 안의 콜백은
  `Visual2DOverlayLayer::CloseContaining(node)`로 자기 내용을 닫는다. `CloseAll()`은 모두 닫는다(Scene이 떠날 때):
  `kept`가 아닌 내용은 `Dismissed` 없이, `kept` 내용은 위 규칙대로.
- 층의 노드는 `RemoveNode`로 지울 수 없다. 창 크기가 바뀌면 막도 Canvas를 덮도록 바뀐다.

### 대화상자 틀(`Modal`)

화면이 가진 `Modal(canvas, ModalStyle, name)`이 `<name>.Overlay`(막)와 `<name>.Panel`(판)을 한 번 만들고 `kept` 내용으로
겹침 층 `Modal` 단에 둔다. 제목·버튼 줄 같은 판 안의 모양은 게임이 만든다.

- 막은 Canvas 전체를 덮고 판 밖의 누르기·휠을 받아 아무것도 하지 않는다(뒤로 가지 않음).
  막 노드는 열린 동안에만 보인다(`Scrim().IsVisible()`가 열림 상태). 층이 닫는 길(`CloseAll` 등)에서도 같다.
- 판은 Canvas 가운데에 둔다. 판이 들어가지 않을 때만 줄인다: 배율 = min(1, (Canvas 폭 − 2×`margin`) / 판 폭,
  (Canvas 높이 − 2×`margin`) / 판 높이), `minimumScale` 이상. 게임의 판은 자기 폭을 따로 맞추지 않는다.
  Canvas 크기가 바뀌면 층의 resize handler로 막과 판을 다시 둔다.
- `SetKeyButtons(enter, escape)`와 `KeyChoice(input, keys)`: 이 대화상자가 키보드를 가진 동안(위에 목록·메뉴·나중 대화상자가
  없음) 포커스 받은 칸이 가져가지 않은 Enter·Esc가 고른 버튼(켜진 것)을 돌려준다. 게임은 그 버튼의 클릭으로 다룬다.
  입력칸에 포커스가 있으면 칸이 `TextSubmitted`·`TextCanceled`를 낸다(IME 조합 중 Enter는 조합만 끝냄).
- `WasDismissed(action)`: 층이 대화상자를 스스로 닫았다는 보고. 게임은 그 대화상자에서 기다리던 일을 버린다.
- `Open`: 다른 대화상자 위로(이미 열려 있으면 맨 위로). 목록·메뉴(`Popup`)와 힌트(`Hint`)는 늘 그 위다.
  열린 동안 키보드 포커스는 그 안에만 있다.
- `Close`: 숨긴다. 안의 눌림·끌기가 끝나 값이 돌아가고 안의 드롭다운 목록이 바로 닫히며, 안의 포커스는 다음 키보드
  Process에 사라진다(입력칸은 확정하지 않음). 내용은 남아 다시 열 수 있다.
- Canvas에 붙지 않은 층이면(`CanOpen()`이 거짓) 노드는 `Modal`이 갖고 열리지 않는다. `Scrim()`·`Panel()`은 늘 쓸 수 있다.

### 목록과 드롭다운

`PopupListComponent`(`CreatePopupList`)는 줄 목록이고 `DropdownComponent`(`CreateDropdown`)는 값 칸이다. 목록은
`ScrollView`·`Scrollbar`를 조합하고, 드롭다운은 목록을 겹침 층에 연다(`Popup` 단, `Dismisses`, 단마다 하나, 키보드 가둠).

- 값은 칸의 것이다. `SetItems`·`SetSelectedIndex`는 액션을 내지 않는다. `SetItems`는 열린 목록을 닫고, 맞지 않는 선택은 첫 항목이 된다.
  항목 밖의 `SetSelectedIndex`는 거짓을 돌려주고 바꾸지 않는다.
- 칸을 누르면 목록이 칸 아래에 열린다. 아래 자리가 없으면 위로, 둘 다 없으면 더 넓은 쪽에 그 공간만큼 짧게 열고 나머지는 스크롤한다.
  Canvas 끝을 넘지 않는다. 너비는 칸 이상, 항목 글 길이에 맞추되 스타일의 최대 너비 이하다. 길이는 칸의 화면 크기 비율을 따른다.
  고른 줄이 위에서 세 번째 줄에 보이게 연다.
- 열린 목록은 칸을 따른다: `SetSelectedIndex`는 그 줄을 고르고 가리키고 보이게 한다. `SetStyle`과 칸의 화면 크기 변화는 목록을 다시 만든다.
- 비활성 칸은 열리지 않는다. 항목이 없으면 칸과 목록에 `No items`(흐린 글)를 보이고 아무것도 고를 수 없다.
- 줄을 누르거나 Enter: 칸 노드에서 `SelectionChanged`(고른 번호), 목록이 닫히고 칸이 값을 바꾼다(`PopupListOwner`).
  Esc·Tab·바깥 누르기·바깥 휠: 칸 노드에서 `Dismissed`, 값은 그대로.
- 키: ↑↓ 한 줄, Home·End 처음·끝, PgUp·PgDn 보이는 줄 수(내림) 만큼. 모두 검색이 남긴 항목 안에서 움직인다.
- 검색(osu!lazer 드롭다운과 같음): 드롭다운이 목록에 칸 자리(꺾쇠 앞까지, `PlaceSearch`)를 주면 목록은 키보드를 가진 채 IME를
  켜고, 친 글을 그 자리의 엔진 입력칸에 넘긴다. 입력칸은 첫 글자에 만든다(열기 비용 없음). 친 글은 칸에 보이고(조합 밑줄
  포함), 목록은 글의 낱말이 모두 들어 있는 항목만 남긴다(부분 일치). 비교는 `Text/SearchText`다: 낱말은 공백(전각 공백
  U+3000 포함)으로 나누고, 글은 Unicode 소문자(불변 로캘, 전역 로캘은 그대로)로, 한글은 자모 낱자로 푼다(음절은 초·중·종성,
  겹모음·겹받침은 두 낱자). 그래서 조합 중인 ㅎ·하·한·한ㄱ·한구가 모두 "한국"과 맞는다. 공백만 친 글은 검색이 아니다.
  결과가 바뀌지 않는 글자(조합의 다음 단계 등)는 가리킴·스크롤을 옮기지 않는다. 확정 전 조합 글로도 거른다. 거르면 남은 첫 항목을 가리키고 맨 위로 스크롤한다. 맞는 항목이 없으면 빈 줄
  하나(`noMatchText`)를 보이고 Enter는 아무것도 고르지 않는다. 목록 크기는 거르는 동안 그대로다.
  - Backspace는 검색 글을 지운다. Home·End는 검색 글이 있으면 칸 안에서, 없으면 목록에서 움직인다.
  - Esc: 검색 글이 있으면 비우고(목록·포커스는 그대로, 가리킴은 고른 항목으로), 없으면 목록을 닫는다. 닫으면 검색도 없어진다.
  - 검색 칸은 글(조합 포함)이 있을 때만 보이고, 없으면 칸의 값이 보인다. 검색 칸은 누르기를 받지 않아 칸 자리를 누르면 언제나
    칸을 누른 것처럼 목록이 닫힌다.
  - 항목을 처음 거를 때 접은 사본을 한 번 만든다. 항목 글 폭 추정도 목록·스타일마다 한 번이다(열린 목록이 매 프레임
    폭을 물어도 항목을 다시 재지 않음).
  - 검색 칸의 자기 보고(글 바뀜·포커스·Enter·Esc)는 목록 안에서 끝나 Canvas 액션으로 나가지 않는다.
  - 걸러진 동안 목록을 다시 만들면(배율·스타일) 가리킨 줄을 보인다. 칸이 움직이면(목록 자리가 그대로여도) 검색 칸이 따라간다.
- 검색 칸이 없는 목록(메뉴)은 목록 노드가 키를 받고, 친 글은 쓰지 않는다.
- 포인터가 줄 위에 머문 채 목록이 스크롤되면 포인터 아래의 새 항목을 가리킨다. 키로 옮긴 뒤에는 포인터를 따르지 않는다.
- 목록은 보이는 줄과 앞뒤 한 줄만 노드로 둔다(항목 1만 개도 같다). 목록 위 휠은 목록이 쓴다(스크롤할 수 없어도).
- 칸이 트리에서 사라지면 목록은 다음 Canvas Update에 닫힌다. 닫힌 목록의 포커스는 다음 키보드 Process에서 사라진다.
- 고른 줄이 없는 목록(메뉴)은 체크가 없고, 포인터나 키가 가리키기 전에는 가리킨 줄도 없다. 그때 ↓·PgDn은 첫 줄, ↑·PgUp은
  끝 줄부터, Enter는 아무것도 고르지 않는다. `SetRulesBefore`의 줄은 위에 얇은 선이 있다(첫 줄 제외). 선 노드는 그 줄을 보일 때만 만든다(구분선 없는 목록에는 없음). `ruleGap`이 있으면
  그 줄 위에 간격을 두고 선을 간격 가운데에 긋는다.

### 팝업 메뉴

`OpenPopupMenu(overlays, owner, point, items, PopupMenuStyle)`는 고른 줄 없는 `PopupList`를 점에 연다. 항목과 실행은 게임의 것이다.

- 점의 오른쪽 아래에 열고, 자리가 없으면 왼쪽·위로 뒤집는다. Canvas 끝(`screenMargin`)을 넘지 않는다.
  너비는 `width` 이상, 항목 글(오른쪽 글 포함)에 맞추되 목록의 최대 너비 이하다. `ruleBefore` 항목 위에 묶음 선을 긋는다.
- 항목의 `detail`은 줄 오른쪽 끝 글(단축키), `checked`는 체크, `enabled`가 거짓이면 흐린 글이고 고를 수 없다(목록의
  `SetRowMarks`). 꺼진 줄은 가리킴이 되지 않는다: 키는 건너뛰고, 포인터가 그 줄 위에 있으면(스크롤로 와도) 가리킴이 없고, 검색은
  첫 켜진 일치를 가리킨다. 오른쪽 글 노드는 그 글이 있는 줄에만 만든다. 항목 글은 오른쪽 글 앞 `detailGap`까지이고 넘치면
  `ShortenText`로 줄임표(…)를 붙여 자른다. `Scaled`는 `detail` 글 크기와 `detailGap`도 키운다.
- 항목 클릭·Enter: owner 노드에서 `SelectionChanged`(번호), 메뉴가 닫힌다. Esc·Tab·바깥 누르기: owner에서 `Dismissed`.
  바깥 누르기는 아래 컨트롤에 가지 않는다. 드롭다운 목록의 정책(`PopupListPolicy`: 단마다 하나, 키보드 가둠)에
  `wheelPassesThrough`를 더해, 바깥 휠은 아래(메뉴를 연 목록)를 스크롤하고 메뉴는 남는다. 드롭다운 목록은 바깥 휠에 닫힌다.
- owner가 트리에서 사라지면 다음 Canvas Update에 닫힌다. 항목이 없으면 열지 않고 0을 돌려준다.

### 툴팁

`Tooltip`(Canvas 하나에 하나, 화면이 소유)이 컨트롤마다 `TooltipContent`(이름, 키 칩, 보조 글, 색 띠, 자리, 큰 글자)를 받아
`Hint` 단에 판을 연다. 판은 포인터를 받지 않는다. 단축키 글을 칩으로 나누는 규칙은 게임의 것이고 엔진은 칩과 사이 글을 그린다.
칩 사이는 `TooltipJoin`(묶음 `Chord`, 대안 `Alternative`)이고 그 글과 폭은 스타일 값이다(기본 "+" 8, "/" 14).

- 포인터가 힌트 있는 컨트롤(또는 자식)에 `delaySeconds` 머물면 뜬다. 힌트가 사라진 지 `warmSeconds` 안에 다른 컨트롤로 옮기면
  `warmDelaySeconds` 뒤에 뜬다. 세 값은 게임이 스타일에 정한다(기본 0: 바로 뜸).
- `Update(input, pointer, enabled)`는 Router의 `Process` 뒤에 부르고, 시간은 그 Router의 `ClockSeconds()`로 잰다. dwell 이벤트를 받지
  않는 까닭은 `SetLine`의 줄이 포인터를 받지 않고, 기다릴 시간이 포인터가 온 순간에 정해지기 때문이다.
- 힌트를 찾고 판의 자리를 잡는 것은 바뀐 때뿐이다: Router가 hit test를 함(`HitTestRevision()`), 힌트나 `enabled`가 바뀜,
  노드가 트리에서 빠짐, 찾아 둔 컨트롤의 자리·크기·보임이 바뀜, 판의 글이 측정됨(판 자리만). 멈춘 포인터 아래로 새로 들어온
  컨트롤이나 줄의 힌트는 `InvalidateHitTest()`를 불러야 나온다.
- 누르기·휠·키는 판을 숨기고, 포인터가 다른 컨트롤로 갈 때까지 그 컨트롤에서 다시 뜨지 않는다. `enabled`가 거짓이면 숨긴다.
- 자리: 컨트롤 아래 `offset`, 아래 자리가 없으면 위. `Right`는 컨트롤 오른쪽(자리가 없으면 아래). 화면 끝 `margin` 안에 둔다.
  화살표는 컨트롤 가운데를 가리킨다.
- 이름만 있는 힌트는 판 최대 폭에서 `WrapText`로 줄을 나누고 판은 줄마다 `lineHeight`씩 커진다. 키 칩이 있으면 판 높이는 칩 높이다.
- 색 띠(`TooltipBand`: 글, 바탕색, 없을 수 있는 글자색)는 이름·보조 글·키 칩 줄 아래에 위에서부터 빈틈없이 쌓인다.
  - 판 폭 = min(`maximumWidth`, max(줄 폭, 띠 폭) + `paddingX` × 2). 띠 폭 = max(`bandMinimumWidth`, 가장 넓은 띠 글 +
    `bandPadding` × 2). 띠는 판 안쪽 폭(판 폭 − `paddingX` × 2)을 채운다. `maximumWidth`보다 넓은 띠 글은 띠 밖으로 넘친다.
  - 판 높이 = 위 여백 + 줄(있으면 줄 높이와 그 아래 여백) + 띠마다 `bandHeight` + 아래 여백(`paddingY`).
  - 띠 글은 가운데 정렬이고, 색은 띠가 주지 않으면 스타일 `band`의 색이다.
  - `large`여도 띠 높이와 글은 스타일 `band` 값이다. 키 칩처럼 고정된 줄이기 때문이다.
- 같은 내용을 다시 `Set`하면 아무것도 하지 않는다. 보이는 판을 다시 만들지 않으므로 폭이 흔들리지 않는다.
- `SetLine`: 포인터를 받지 않는 줄(카드 제목)의 힌트. 포인터가 그 줄 위에 있고 가리킨 컨트롤이 그 줄을 품을 때만 뜬다.
- 컨트롤이 트리에서 사라지거나 겹침 층이 모두 닫히면(`CloseAll`) 판도 닫힌다.

### 흐르는 글자와 줄바꿈

- `MarqueeTextComponent`(`CreateMarqueeText`): 글이 칸보다 넓으면 `pauseSeconds` 멈춘 뒤 왼쪽으로 흐르고 `gapCharacters` 뒤에 같은
  글의 둘째 사본이 따른다(글 내용 하나를 공유). 칸에 맞는 글은 멈춰 있다. 렌더러가 잰 폭을 쓰므로 새 글은 한 프레임 뒤에 흐른다.
- `Text/SearchText`: `SearchFold`(Unicode 소문자, 한글 자모 낱자), `SearchWords`(공백·U+3000으로 나눈 접힌 낱말),
  `ContainsSearchWords`. 드롭다운 검색이 쓰고, 게임의 다른 검색도 같은 규칙을 쓸 수 있다.
- `Text/TextWrap`: `EstimateTextWidth`(코드 포인트마다 `GlyphShares` × 크기, 기본 넓은 글자 1·공백 0.3·나머지 0.6; 목록과
  툴팁은 나머지 0.58)와 `WrapText`. 공백 뒤에서 나누고, 가나·한자는 아무 글자 뒤에서, 한글은 단어째 둔다. 한 줄보다 긴 단어는
  글자 사이에서 나누고 서로게이트 쌍은 자르지 않는다. 글에 있던 줄바꿈은 지킨다.

### 버튼·스위치·탭·슬라이더·숫자 상자

| 컨트롤 | 만들기 | 알림 | 스타일 |
| --- | --- | --- | --- |
| 버튼 | `CreateButton(parent, bounds, text, ButtonStyle)` | 위에서 눌렀다 위에서 떼면 `Clicked` | 틀(`ControlFill`, 모서리 포함), 글, 비활성 글, 아이콘(앞), 안쪽 여백, 밑줄(`ControlFill`·`underlineHeight`) |
| 스위치 | `CreateSwitch`, `SetCaption` | 노드 어디든(캡션 포함) 클릭이 뒤집고 `ValueCommitted`(켬 1, 끔 0) | 켬·끔 트랙, 비활성 알파, 손잡이, 트랙 크기(0이면 노드 크기), 캡션 글·자리(앞·뒤)·간격·비활성 색 |
| 탭 묶음 | `CreateTabGroup(parent, bounds, tabs, TabStyle)` | 고르지 않은 켜진 탭 클릭만 `SelectionChanged`(번호) | 글, 고른 글, 꺼진 글, 배경, 고른 탭 배경(`chosenBackground`), 고르지 않은 탭 테두리(`border`·`borderThickness`), 밑줄, 간격, 휠 한 칸 |
| 숫자 상자 | `CreateNumberBox(parent, bounds, NumberBoxRange, value, NumberBoxStyle)`, `SetCaption` | 끄는 중 바뀔 때마다 `ValueChanged`, 놓을 때 `ValueCommitted` 하나. 휠 한 칸·↑↓·입력 확정은 값이 바뀌면 `ValueCommitted` | 상자 틀(`ControlFill`, 상자의 상태: hover·눌림·키보드·비활성), 상자 글(`TextFieldStyle`, 그 틀은 쓰지 않음), 캡션 글·폭(0이면 없음)·간격, 상자 폭(0이면 남은 자리), 단위 글·간격, 끌기 한 틱 거리(`pixelsPerStep`)·문턱(`dragThreshold`) |
| 슬라이더 | `CreateSlider(parent, bounds, SliderRange, value, SliderStyle)` | 끄는 중 바뀔 때마다 `ValueChanged`, 놓을 때 `ValueCommitted` 하나 | 레일·채움·손잡이(각각 `ControlFill`), 레일 높이, 손잡이 크기(`knobSize`, 0인 축은 손잡이 그림 크기, 그림도 없으면 `DefaultKnobSize`), 값 자리(폭·간격·글·뒤 글자) |

- 버튼: 누른 채 밖으로 나가면 눌림 모양을 지키고 밖에서 떼면 클릭이 아니다. 비활성 버튼은 누르기를 받지 않는다.
  틀은 노드의 Sprite가 노드의 상태로 그린다. 밑줄·아이콘은 자식이고 `ButtonStyleComponent`가 버튼의 상태로 칠한다. 크기가 0이면
  부품을 만들지 않는다. 기운 주 버튼은 틀 그림(조각)과, 글이 기운 끝에 닿지 않게 넓힌 `padding`으로 만든다.
- 탭: `Tab::enabled`가 거짓인 탭은 꺼진 글로 그리고 누르기를 받지 않는다. `chosenBackground`가 있으면 고른 탭만 그 배경이고
  (Segmented), `borderThickness`가 있으면 고르지 않은 탭에 네 변 선을 긋는다.
- 슬라이더의 레일·채움은 그림 조각 규칙으로 그린다(채움이 두 끝보다 짧으면 끝을 같은 비율로 줄인다). 손잡이는 조각 없이 통째다.
  세 부분은 슬라이더 하나의 상태(끄는 중은 눌림)로 칠한다. 양 끝값은 범위가 단계의 배수가 아니어도 닿는다.
- 스위치·탭·슬라이더·숫자 상자의 `SetOn`·`SetChosen`·`SetTabs`·`SetValue`는 알리지 않는다. 비활성이면 누르기를 받지 않는다.
- 캡션이 있는 스위치는 줄 전체가 스위치다: 트랙은 오른쪽 끝(`captionAfterTrack`이면 왼쪽 끝)에 높이 가운데로, 캡션은 남은 자리에
  `captionGap`만큼 떨어져 놓인다. 비활성이면 캡션은 `disabledCaption` 색, 없으면 비활성 알파로 그린다.
- 탭 묶음은 가로 `ScrollView`다. 탭 너비는 주는 값이고 넘치면 휠로 스크롤한다. 새 탭 목록은 고른 번호가 남아 있으면 지킨다.
- 숫자 상자(`NumberBoxComponent`): 값은 double이고 `decimals` 자리로 반올림해(0이면 정수, 최대 6자리) `[minimum, maximum]`
  안에 둔다. 반올림은 값의 가장 짧은 십진 글로 0에서 먼 쪽 반값을 올린다(`RoundToPlaces`: 2자리에서 1.005는 1.01).
  범위 양 끝도 같은 자리로 반올림한다. 양 끝은 0에서 `NumberBoxRange::Limit(decimals)` = 10^(15 − decimals) 안이다
  (정수 1e15, 6자리 1e9). 그래서 값은 자리까지 15자리 이하이고, double이 정확히 담아 보이는 그대로다.
  - 한 틱(끌기 `pixelsPerStep`, 휠 한 칸, ↑·↓ 한 번)은 지금 값에서 `step`을 더하거나 뺀다. 슬라이더와 달리 step의 배수로
    맞추지 않는다(2.33에서 0.05 한 틱은 2.38). `step`은 마지막 자리의 배수로 준다(0.05와 2자리).
  - 끌기: 상자를 누른 채 가로로 `dragThreshold` 이상 움직이면 누를 때 수(치던 글이 숫자면 그 수)에서 `pixelsPerStep`마다
    한 틱이다. 놓으면 키보드를 놓는다. 놓지 않고 끝난 끌기(숨김·비활성, 라우터 `Reset`)는 누를 때 값과 글을 그대로
    되돌리고 알리지 않는다(치던 글은 계속 쳐 있다). 끄는 중 Esc는 되돌리고 친 글도 버린다. 끄는 중 Enter와 포커스 잃음은
    끌기를 같은 방법으로 되돌린 뒤 끌기 전에 친 글을 받는다.
  - 입력: 그만큼 움직이지 않은 누르기는 클릭이고 상자가 키보드를 받는다. 글 편집은 자식 입력칸(충돌체 없음)이 하고 상자가
    차례·입력을 넘긴다(드롭다운 검색과 같다). 글자는 숫자·`-`·`.`이고 치기와 붙여넣기가 같다. Enter와 포커스 잃음은 글을
    값으로 받아 자리로 반올림하고 범위에 둔다(정수 상자의 1.5는 2, [0, 100]의 -5는 0). 바뀌었으면 알린다.
    숫자로 읽을 수 없는 글과 Esc는 값을 다시 보이고 알리지 않는다.
  - 휠·↑↓는 켜진 상자가 키보드를 가질 때만 쓴다. 그래서 목록 안 상자 위의 휠은 목록을 스크롤한다. 휠의 한 칸보다 작은
    회전은 모은다.
  - 상자만 누르기를 받는다(캡션·단위 제외). 비활성이면 누르기와 키보드를 받지 않고 캡션·단위를 흐리게 그린다.
  - 상자 틀은 자식 입력칸 뒤의 부품이고 상자 노드의 상태(`ControlStateOf`, 키보드를 가지면 focused)로 칠한다.
  - `FormatNumber(value, decimals)`·`ParseNumber(text)`·`RoundToPlaces(value, decimals)`가 보이는 글, 읽기, 반올림을
    맡는다(`-0`은 보이지 않는다).
- 슬라이더: 값은 범위 안에서 `step`에 맞춘다. 트랙(값 자리 제외)만 누르기를 받는다. 끌기는 트랙 밖에서도 따라가고 값은 끝에서
  멈춘다. 놓지 않고 끝난 끌기(라우터 `Reset`, 숨김·비활성)는 누를 때 값으로 되돌리고 알리지 않는다.

## Sprite 이미지와 인스턴싱

- 이미지는 크기가 달라도 된다(로드는 [이미지 캐시](Visual2DRendererLifecycle.md#이미지-캐시)).
- `GetImageSize(ImageHandle)`은 디코드한 픽셀 크기다. 잘못됐거나 놓은 handle이면 빈 `std::optional`이다.
  Sprite Bounds는 Client가 정한다.
- 이미지의 위쪽은 Sprite 로컬 `+Y`다. 자산별 뒤집기가 필요 없다.
- `SpriteVisualComponent::SetUvTransform`(cover/crop UV)과 `SetCornerRadius`(로컬 Canvas 단위의 둥근 모서리)는
  인스턴스 데이터라서 배치를 깨지 않는다.
- `SetDuotone(ImageDuotone{dark, light, darkLevel, lightLevel, opaqueAlpha})`: 그림의 제 색 대신 두 색으로 그린다(gradient map).
  픽셀의 밝기(저장된 색의 Rec. 709 luminance)가 `darkLevel` 이하면 `dark`, `lightLevel` 이상이면 `light`, 그 사이는 고르게 섞는다.
  알파는 그림의 알파를 0..`opaqueAlpha` 구간에서 0..1로 늘린 값에 고른 색의 알파를 곱한다(0.5면 반투명한 그림이 불투명한 모양이
  된다). 그 결과에 tint를 곱하는 것은 그림과 같다. 그림에 구워진 글자가 새 색에서도 대비를 유지하므로 스킨 그림의 모양을 벗어나지
  않는 채움·강조에 쓴다. 두 색이 같으면 그림 모양을 한 색으로 칠한다. `nullopt`(기본)면 그림의 제 색이고, 그림 없이 색만 그리는
  Sprite는 달라지지 않는다. 색과 수준은 1/255 단위로 그리며, 인스턴스 데이터라서 배치를 깨지 않는다.
- `SetSlices(ImageSlices{left, right, source})`: 그림을 세 조각(왼쪽 끝·가운데·오른쪽 끝)의 그림 패킷 3개로 그린다. 끝은 그려지는
  높이에 맞춰 같은 비율로 커지고(끝 폭 = `left` × 높이 ÷ `source.height`) 가운데만 가로로 늘어난다. 폭이 두 끝의 합보다 좁으면 두
  끝을 같은 비율로 줄이고 가운데는 그리지 않는다. 조각은 그림 전체를 쓰고 UV 변환·모서리는 쓰지 않는다. 색 칠은 조각하지 않는다.
- 두 끝의 합이 그림 폭을 다 덮으면(`left + right > source.width - 1`) 두 끝을 같은 비율로 줄여 그림 가운데 1픽셀
  (`ImageSlices::MiddlePixels`)을 남긴다(`ImageSlices::Fitted`). 그래서 가운데 조각이 끝과 겹친 곳을 읽지 않는다.

## 자식 clip rect

- `Visual2DNode::SetClipRect`는 node-local 사각형으로 그 노드의 subtree 전체를 자른다. `ClearClipRect`로 푼다.
- 중첩 clip은 교집합이다. hit test도 같은 clip을 쓴다(스크롤 viewport 밖의 버튼은 입력을 받지 않는다).
- clip은 축에 정렬된 사각형이다. 회전한 노드의 clip은 Canvas AABB로 바뀐다.

## 화면과 곡면

```text
화면: Mouse pixel → MapScreenPointer → Canvas 논리 좌표 → InputRouter
월드: Mouse pixel → CreateWorldPointerRay → PlaneVisual2DSurface 또는 MeshUvVisual2DSurface
      → UV → Canvas 논리 좌표 → InputRouter
```

- `WorldSpaceVisual2DCanvas`는 Canvas를 상속하지 않고 `Visual2DCanvas`와 `IVisual2DSurface`를 합성한다.
- 표시 Mesh와 입력 Surface에는 같은 Shape, UV, world transform을 쓴다.
- 곡면은 `RenderToTexture`로 Canvas를 먼저 그리고 그 텍스처를 Mesh에 입힌다.

## 간단한 사용 예

```cpp
PhantomCore::Visual2DCanvas canvas;
canvas.SetViewportSize({1920.0F, 1080.0F});

auto& sprite = canvas.CreateNode(PhantomCore::Anchor::BottomCenter, "Character");
sprite.SetBounds({0.0F, 48.0F, 128.0F, 128.0F});
sprite.AddComponent<PhantomCore::SpriteVisualComponent>().SetImage(image);
sprite.AddComponent<PhantomCore::RectangleCollider2DComponent>();
sprite.AddComponent<PhantomCore::PointerReceiverComponent>(handler);

PhantomCore::Visual2DInputRouter input;
input.Process(canvas, pointerSnapshot);
renderContext.visual2DRendering->SubmitScreen(canvas, renderContext);
```

`SceneGameClient`를 쓰는 화면은 [SceneGameClient 화면 사용법](Visual2DRendererLifecycle.md#scenegameclient-화면-사용법)을 따른다.

## Transparent PNG composition

- 화면 Canvas 안에서는 트리의 paint 순서대로 사각형·이미지·글자를 번갈아 그린다.
  사각형과 이미지의 알파는 배경과 이미 그린 글자에 함께 적용된다.
- `TextRenderSystem`에 직접 제출한 텍스트는 모든 화면 Canvas 뒤에 그린다.

## 월드 평면 Canvas

`SubmitPlane(canvas, context, surfaceWorld, surfaceWorldSize, viewProjection)`:

- Canvas(사각형·이미지·글자)를 트리 paint 순서로 합성해 패널 한 장으로 제출한다.
- 자식의 Z는 3D 깊이로 쓰지 않는다. 3D 물체는 패널 평면 기준으로 가린다.
- 패널은 투명 메시와 같다: 깊이 검사를 하고 깊이를 쓰지 않는다. 월드 투명 메시 사이의 순서는 제출 순서다.
- 투명한 영역은 뒤쪽 3D 물체를 보여 준다.
- 내부 타깃의 픽셀 수는 Canvas 논리 폭·높이를 올림한 값이다. 해상도를 따로 정하는 API는 없다.
- `surfaceWorldSize`가 양의 유한값이 아니거나 Canvas가 최대 텍스처 크기를 넘으면 계약 위반(`FailContract`)이다.
- 제출마다 snapshot이 따로다. 제출 뒤 Canvas를 고쳐 다시 제출하거나 해제해도 앞선 패널은 바뀌지 않는다.
- 내부 타깃을 만들 descriptor가 없으면([용량](Visual2DRendererLifecycle.md#이미지-캐시)) 그 패널만 그리지 않는다.
  타깃이 있는 다른 패널은 그대로 그린다. 프레임마다 다시 시도해 descriptor가 나면 그 프레임부터 그린다.
  엔진 기록(`IEngineDiagnosticSink::OnEngineRecord`)에 그 상태가 이어지는 동안 한 줄이 남는다.
- Canvas 크기가 바뀐 패널은 새 타깃이 필요하다. descriptor가 없으면 옛 타깃을 놓고 그리지 않으며, 옛 타깃을 그린
  프레임이 끝나 그 descriptor가 돌아오면 다시 그린다.
- 개발용 화면 표시([구성](EngineIntegration.md))가 있는 Debug·QA는 그 패널 자리에 `NO SLOT` 텍스처(자홍·검정 줄무늬,
  64×64)를 그린다. 이 텍스처는 렌더러를 만들 때 블록 하나를 잡아 둔다. Release는 아무것도 그리지 않는다.

![타깃이 없는 가운데 패널의 NO SLOT 표시](Images/PlaneNoSlot.png)

검증: `PhantomCore.Collision.Tests.exe --visual2d-pixels`, `--texture-lifetime`(`PlaneTargetTests`).

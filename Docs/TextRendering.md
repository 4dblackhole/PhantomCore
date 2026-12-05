# 텍스트 렌더링

`TextRenderSystem`(`Engine/Graphics.D3D12/Text/TextRendering.h`)은 글꼴·색·크기·굵기·정렬을 바꿀 수 있는 2D 텍스트를 그린다.
DirectWrite가 글꼴 선택, 레이아웃, shaping, 글리프 그림을 맡고 엔진의 D3D12 글리프 아틀라스가 합성한다.
Direct2D와 D3D11-on-12는 쓰지 않는다. DirectWrite 타입은 공개 API에 나오지 않는다.

## 수명과 호출 시점

1. Client나 Scene의 `Initialize`에서 `EngineServices::textRendering`으로 글꼴을 로드하고 `FontHandle`을 보관한다.
2. `Render`에서 `RenderContext::textRendering`에 제출한다. 전역 디버그 텍스트는 `SceneGameClient::OnClientRendered`에서 낸다.
3. 프레임 끝에 월드 메시, 화면 Canvas, 직접 제출한 텍스트 순서로 기록한다.

- `Submit`은 바로 그리지 않는다. Canvas 글자는 사각형·이미지 사이의 트리 순서에, 직접 제출한 텍스트는 모든 화면 Canvas 뒤에 그린다.
- 제출 순서대로 그리므로 반투명 텍스트의 합성 순서가 바뀌지 않는다.
- 배치 하나는 글리프가 어느 아틀라스 페이지에 있든 draw 한 번이다(페이지마다 나누면 페이지가 늘 때 draw 수가 폭증한다).
  `TextRenderStatistics::drawCalls`가 draw 수를 센다.
- 글자·이미지·메시가 descriptor 힙 하나를 함께 쓴다. 화면 글자와 텍스처 글자(off-screen Canvas)의 아틀라스가 64칸 블록을
  하나씩 빌린다(힙 용량은 [이미지 캐시](Visual2DRendererLifecycle.md#이미지-캐시)).

## 글꼴 로드

```cpp
PhantomCore::FontHandle fileFont = services.textRendering.LoadFontFile(L"assets/fonts/MyFont-Regular.ttf");
PhantomCore::FontHandle systemFont = services.textRendering.LoadSystemFont(L"Segoe UI");
std::variant<PhantomCore::FontHandle, std::string> memoryFont = services.textRendering.TryLoadFontMemory(fontBytes);
```

- 없는 파일, 글꼴이 아닌 파일·bytes, 설치되지 않은 family는 예상할 수 있는 실패다. `TryLoadFontFile`/`TryLoadSystemFont`/
  `TryLoadFontMemory`는 이유를 `std::variant<FontHandle, std::string>`으로 돌려준다.
  `LoadFontFile`/`LoadSystemFont`는 같은 이유를 `std::runtime_error`로 던진다(반드시 있어야 하는 글꼴용).
- 파일 글꼴은 Windows에 설치하지 않아도 된다. 상대 경로의 기준은 실행 파일의 디렉터리다.
- 메모리 글꼴은 글꼴 파일 하나의 bytes(`std::span<const std::byte>`)를 복사하지 않고 빌린다.
  **bytes는 그것으로 만든 `FontHandle`과 그 글꼴을 쓰는 모든 레이아웃(`TextLayoutHandle`, LRU 항목 포함)보다 오래 살고
  그동안 바뀌면 안 된다.** 실행 파일의 RCDATA 리소스는 이 계약을 지킨다.

Visual2D는 `FontHandle` 대신 backend-neutral 글꼴 descriptor를 쓴다.

```cpp
label.GetComponent<PhantomCore::TextVisualComponent>()->SetFont({PhantomCore::TextFontSource::System, L"Segoe UI"});
```

- `TextFontSource`: `Default`(renderer의 기본 글꼴), `System`(value = family 이름), `File`(value = 실행 파일 기준 경로),
  `Memory`(`bytes` = 빌린 글꼴 파일 bytes. 주소와 크기가 같으면 같은 글꼴).
- Visual2D renderer는 해석한 글꼴을 종료까지 보관한다. `Memory` bytes는 renderer보다 오래 살아야 한다.
- 글꼴을 읽지 못하면 renderer는 그 글꼴을 처음 해석할 때 한 번만 이유를 `std::runtime_error`로 던진다.
  그 뒤 그 글꼴의 글자는 그리지 않고 측정값도 갱신하지 않으며 다시 던지지 않는다. 기본 글꼴로 대체하지 않는다.
  화면 Canvas에서 던지면 `Run`이 끝난다.

## 문자열 제출

```cpp
PhantomCore::TextDrawCommand command;
command.positionPixels = {24.0F, 24.0F};       // 클라이언트 영역 좌상단 기준
command.layoutSizePixels = {640.0F, 96.0F};    // 정렬과 줄바꿈에 쓰는 사각형
command.horizontalAlignment = PhantomCore::TextHorizontalAlignment::Center;
command.style.font = fileFont;
command.style.fontSizePixels = 32.0F;
command.style.color = {0.9F, 0.2F, 0.4F, 1.0F}; // 선형 RGBA
renderContext.textRendering->Submit(L"Hello, rhythm!", command);
```

- 나머지 필드(`depth`, `transform`, `clipRectPixels`, `verticalAlignment`)와 기본값은 `TextDrawCommand` 선언에 있다.
- 글꼴이 비었거나 크기·레이아웃이 유효하지 않으면 제출은 오류다.
- `TextStyle::fontWeight`와 `TextVisualComponent::SetFontWeight`는 OpenType 굵기 1~999다(기본 400, bold 700).
  범위 밖 값은 오류로 거부하고 이전 스타일을 유지한다. 글꼴이 제공하는 face·가변 굵기를 DirectWrite가 고른다.

## 배치 유지와 Visual2D 계약

```cpp
auto layout = services.textRendering.CreateLayout(L"Hello, rhythm!", command); // 글꼴·문자열·크기·영역·정렬이 바뀔 때
renderContext.textRendering->Submit(layout, command);                          // 위치·transform·색·depth·clip만 적용
```

- handle 제출은 command의 글꼴·크기·영역·정렬을 다시 적용하지 않는다. 그 값이 달라지면 새 handle을 만든다.
- `TextLayout::SizePixels()`는 배치의 실제 문자열 폭과 높이다.
- 문자열 제출과 `CreateLayout`은 2,048항목 LRU를 공유한다. 보관한 handle은 LRU에서 밀려난 뒤에도 유효하다.

Visual2D:

- `TextPacket::text`는 문자열·글꼴·크기·정렬을 담은 불변 `TextContentHandle`이다. 게시한 뒤 바꾸지 않는다.
- `TextVisualComponent`와 ComboBox는 내용·스타일이 바뀔 때만 payload를 바꾼다.
  색·위치·clip·`SetTextOffset`·`SetRepeatOffset` 변경은 배치를 다시 만들지 않는다.
- repeat는 같은 배치를 두 번 제출할 뿐이다. 애니메이션은 Client가 한다.
- renderer는 payload를 약한 참조로 추적한다. 원본이 사라지면 배치를 회수한다.
- `TextVisualComponent::MeasuredSize()`는 마지막 렌더에서 계산한 논리 크기다. 첫 렌더 전에는 비어 있다.
  여러 영역에 같은 payload를 그리면 마지막 pass의 값이다. 엔진 Update/Render 스레드에서 읽는다.

caret stop(입력칸의 커서·클릭 위치):

- `TextDrawCommand::measureCaretStops`로 만든 배치만 `TextLayout::CaretStopsPixels()`를 갖는다. 그리는 바로 그
  `IDWriteTextLayout`의 첫 위치(정렬 반영)에 클러스터 폭을 누적한 값이다(0과 끝 포함, 왼쪽에서 오른쪽). 이 플래그는 배치
  캐시 키에 들어간다. 다른 배치는 비용이 없다.
- Visual2D는 `TextVisualComponent::SetCaretStopsRequested(true)`인 글만 요청한다. renderer가 그릴 때 크기와 같은 배율로
  나눈 논리 단위 stop을 `TextMeasurement::caretStops`에 한 번 게시하고, `CaretStops()`로 읽는다. 내용이 바뀌면 측정이
  새로 만들어지므로 다음 그리기 전까지 비어 있다.
- 단일 행·왼쪽에서 오른쪽 글만 다룬다. `MaximumDrawnTextUnits`(1,000 UTF-16)를 넘는 글은 잘린 글의 stop이다.

## 글리프 캐시와 GPU 처리

- 아틀라스 페이지는 1024×1024 한 채널 회색조다(ClearType이 아니다). 기본 예산은 16페이지(16 MiB), 최대 64페이지다.
  예산은 아틀라스 픽셀만 센다.
- 글리프 그림은 face, glyph index, 픽셀 크기별로 공유한다. clip 밖의 글리프는 만들지 않는다.
- 지금 제출했거나 GPU가 쓰는 페이지는 회수하지 않는다. 지금 글자를 그리는 데 필요하면 64장까지 늘리고,
  가장 오래 안 쓴 페이지부터 다시 쓴다. 예산을 넘은 페이지는 이후 프레임에 해제한다.
- 64장이 모두 사용 중이면 그 프레임의 새 글리프는 빈칸이다(`TextRenderStatistics::skippedGlyphs`). 자리가 나면 그려진다.
  실행마다 한 번 `OnEngineRecord`에 한 줄을 남긴다.
- 배치는 아틀라스 위치를 보관하지 않는다. 페이지를 회수해도 오래 보관한 handle은 안전하다.
- 글리프 추가 때문에 GPU를 기다리지 않는다.
- `Statistics()`는 그 `renderIndex`의 배치 생성, 글리프 그림, 제출, 빈칸, 업로드, 페이지, 회수, draw 수다
  (`TextRenderStatistics`). GPU 시간이나 프로세스 메모리는 아니다.

## 글자 크기와 창 크기

- 글리프 그림은 em 160픽셀(120pt, 96dpi)까지만 만든다. 더 큰 글자는 그 그림을 확대한다(그림 파일을 쓰는 편이 선명하다).
  배치(위치·줄바꿈)는 요청한 크기대로 한다.
- 그림이 아틀라스 한 장에 들어가지 않는 글리프는 빈칸이다.
- 화면 Canvas(`CanvasScaleMode::FixedHeight`)의 글자는 창 높이 1080픽셀 기준으로 배치하고 그림을 만든 뒤 실제 창 크기에 맞춘다.
  창 크기를 바꿔도 배치와 글리프를 새로 만들지 않고 줄바꿈도 같다. 창 높이가 1080보다 크면 확대되어 부드러워진다.
- `Fixed` Canvas와 직접 제출한 글자는 요청한 픽셀 크기 그대로다. render target Canvas는 target 크기를 따른다.
- Visual2D 라벨 하나는 앞 1,000 UTF-16 단위까지만 그린다(서로게이트 쌍 가운데면 그 앞에서 자른다).
  `TextVisualComponent::Text()`는 전체 글을 돌려준다.
- 수평 단색 글리프만 그린다. 컬러 이모지, 세로쓰기, underline, strikethrough, inline object, SDF 확대는 지원하지 않는다.

## SDK 회귀 검증

`PhantomCore.Collision.Tests.exe`의 기본 실행(Visual2D payload 재사용·무효화·측정·repeat)과 `--text-rendering`,
`--text-boundaries`, `--text-pixels`, `--window-width`, `--visual2d-pixels`. 옵션마다 별도 프로세스로 실행한다
([Testing.md](Testing.md)).

## 성능 오버레이

엔진은 `UpdateContext::performance`로 성능 표본만 전달하고 오버레이 텍스트를 제출하지 않는다.
글꼴, 단축키, 표시 여부, 배치는 Client가 정한다([PerformanceStatistics.md](PerformanceStatistics.md)).

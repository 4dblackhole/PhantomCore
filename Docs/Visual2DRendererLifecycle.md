# Visual2D Renderer 소유권과 수명

Visual2D 렌더러와 Canvas·이미지를 누가 소유하고 언제까지 유효한지, 그리고 쓰는 법이다.
노드 모델·좌표·입력은 [Visual2DArchitecture.md](Visual2DArchitecture.md),
배치·텍스처 소유는 [Visual2DPerformanceAndOwnership.md](Visual2DPerformanceAndOwnership.md)에 있다.

## 소유 관계

```text
D3D12Renderer ─ MeshRenderSystem, TextRenderSystem, Visual2D 렌더러(공개 계약은 Visual2DRenderSystem)
SceneGameClient ─ ScreenVisual2DManager ─ 화면 Canvas, 경로별 이미지 등록, Update / resize / 제출
Scene ─ ScreenCanvasHandle과 빌린 node 포인터, Canvas별 Visual2DInputRouter, 월드·오프스크린 Canvas와 렌더 타깃
```

- `D3D12Renderer`가 Visual2D 렌더러 하나를 소유한다. Scene은 렌더러를 만들거나 초기화·종료하지 않는다.
- Client는 `Visual2DRenderSystem`만 본다. Initialize에서는 `EngineServices::visual2DRendering`,
  Render에서는 `RenderContext::visual2DRendering`으로 쓴다.
- 초기화 순서는 D3D12 장치, Mesh, Text, Visual2D이고 종료는 그 반대다.

## SceneGameClient 화면 사용법

`SceneGameClient::ScreenVisuals()`(`ScreenVisual2DManager`)가 화면 Canvas의 Update·resize·제출과 이미지 등록을 소유한다.
Scene은 `Render`에서 제출하지 않는다.

```cpp
scenes.RegisterScene<MyScene>(
    "Main", PhantomCore::SceneRetention::KeepAlive, std::ref(ScreenVisuals()));

void MyScene::Initialize(const PhantomCore::EngineServices&)
{
    // ImageLease, declared before canvasHandle_. A built-in file the installation must have; the game decides
    // what a failure means (here a bug).
    auto leased = visuals_.TryLeaseImage("assets/images/player.png");
    if (std::holds_alternative<std::string>(leased))
        FailContract("The player image is part of the installation.");
    player_ = std::get<PhantomCore::ImageLease>(std::move(leased));
    canvasHandle_ = visuals_.CreateOwnedCanvas();
    PhantomCore::CreateSprite(canvasHandle_.Get()->Root(), {-64.0F, -64.0F, 128.0F, 128.0F}, player_.Get());
}

void MyScene::BeginScene() { canvasHandle_.SetVisible(true); }
void MyScene::EndScene() noexcept { canvasHandle_.SetVisible(false); }
```

- `CreateOwnedCanvas`는 이동 전용 `ScreenCanvasHandle`을 돌려준다. `Reset`하거나 handle이 소멸하면 Canvas 등록이 풀린다
  (초기화 중 예외나 `DestroyOnExit` 전환에서도 Canvas가 남지 않는다).
- `Shutdown`에서는 InputRouter를 먼저 `Reset`하고 handle을 `Reset`한다. 빌린 node 포인터(`Borrowed<Visual2DNode>`)는 handle보다 먼저 버린다. 검사 구성은 남은 빌림을 멈춰 알린다.
- handle은 `ScreenVisual2DManager`보다 오래 살면 안 된다. 관리자는 Client 종료 때 남은 Canvas와 이미지 등록을 정리한다.
- 화면 위치와 Z는 `SetPlacement(screenOrigin, zOrder)`로 정한다
  ([두 단계 Z-Order](Visual2DPerformanceAndOwnership.md#두-단계-z-order)).

## 저수준·월드 Canvas 사용법

직접 `IGameClient`를 구현하거나 월드·곡면 UI를 만들 때만 쓴다.

```cpp
auto made = services.visual2DRendering->CreateCanvasRenderTarget(960, 630);    // Initialize
if (auto* target = std::get_if<RenderTargetTextureHandle>(&made)) panelTarget_ = std::move(*target);

context.visual2DRendering->SubmitScreen(canvas_, context);                    // Render
context.visual2DRendering->RenderToTexture(curvedCanvas_, panelTarget_, context);
```

- `RenderContext`와 그 `visual2DRendering` 포인터는 엔진이 연 그 프레임 안에서만 유효하다.
- 평면 패널은 `SubmitPlane`을 쓴다([월드 평면 Canvas](Visual2DArchitecture.md#월드-평면-canvas)).
- `CreateCanvasRenderTarget`은 타깃 또는 만들지 못한 이유를 돌려준다. descriptor가 없을 때([용량](#이미지-캐시)) 이유가
  오고 아무것도 만들어지지 않는다. 타깃이나 텍스처 세트를 놓은 뒤 다시 부르면 된다.

## 여러 Canvas와 오프스크린 패스

- 한 프레임에 여러 Canvas를 화면과 서로 다른 렌더 타깃에 그릴 수 있다.
- `SubmitScreen`은 draw 목록을 복사해 보관한다. 제출 뒤 Canvas나 node를 지워도 그 프레임의 내용은 유지된다.
- 프레임 끝의 기록 순서: 월드 Mesh와 평면 → Z순 화면 Canvas → 직접 제출한 Text → `ReadImage` 복사.
- `RenderToTexture`는 부른 자리에서 바로 기록한다. 같은 프레임의 뒤쪽 Mesh가 그 텍스처를 샘플링할 수 있다.
- 렌더 타깃 handle은 그 프레임의 fence가 끝날 때까지 렌더러가 보관한다. Scene이 프레임 직후 지워도 된다.

## 이미지 캐시

- 경로는 정규화하고 대소문자를 무시해 키로 쓴다. 같은 경로는 놓기 전까지 같은 handle이다.
- 없거나 열 수 없는 파일은 예상할 수 있는 실패다. `Visual2DRenderSystem::LoadImageFile`과
  `ScreenVisual2DManager::TryLeaseImage`는 이유를 `std::variant`의 문자열로 돌려주고 아무것도 쓰지 않는다.
  반드시 있어야 하는 파일도 같은 값을 받고, 그 실패가 무엇인지(설치 손상, 버그)는 부르는 쪽이 정한다.
  장치나 WIC 자체의 실패는 모두 던진다.
- handle은 바로 받고 픽셀은 worker가 읽는다. 그때까지 그리지 않는 것, 상태 조회, 디코드에서만 실패하는 파일, 대체 파일은
  [파일 이미지 읽기](Visual2DPerformanceAndOwnership.md#파일-이미지-읽기)에 있다.
- 파일 디코드는 장치 없이 `Texture/ImageFileDecoding`(`DecodeImageFile(path, step)`)이 한다. 읽기 worker와 CPU 테스트가 같은 함수를 쓴다.

필요 크기로 읽기(`Rendering/ImageFit.h`):

- `LoadImageFile(path, ImageFit)`·`TryLeaseImage(path, fit)`·`LeaseImage(path, fit)`은 그림이 화면 픽셀
  `coverWidth`×`coverHeight` 상자를 덮을 만큼만 읽는다. 기본값 `{0, 0}`은 파일 크기 그대로다. 키우지 않는다.
- 단위는 화면 픽셀이다. 논리 크기 × 배율은 호출자가 계산한다.
- 상자는 크기 단계로 바꾼다(`ImageFitStep`): 긴 변을 2의 거듭제곱으로 올림, 최소 64.
- 디코드 크기(`ImageFitExtent`)는 비율을 지켜 짧은 변이 단계가 되는 크기다(올림). 짧은 변이 단계 이하면 파일 크기다.
  상자 비율과 무관하게 단계×단계 정사각형을 덮으므로 한 단계가 그 단계의 모든 상자를 맡는다.
- 캐시 키는 경로 + 단계다. 다른 단계는 다른 handle이고 각각 놓는다. 같은 경로와 단계는 같은 handle이다.
- 살아 있는 그림이 요청 단계를 맡으면(`ImageStepCovers`) 다시 읽지 않는다. 요청은 자기 handle을 받고 텍스처 칸만 함께 쓴다.
  칸은 그것을 쓰는 handle이 모두 놓일 때 놓인다. 그래서 큰 단계를 등록한 뒤 앞 handle을 놓아도 새 handle은 그대로 그린다.
- 줄였는지는 디코드할 때 기록한다(`TextureInfo::reduced`: 파일 크기로 읽은 것보다 작게 나옴).

| 가진 그림 | 맡는 요청 |
| --- | --- |
| 줄지 않음(단계 0, 또는 파일이 단계를 넘지 않음) | 모든 단계 |
| 단계 s로 줄여 읽음 | s 이하의 단계(0 제외) |

- 맡는지는 칸을 읽은 단계로 본다(칸을 함께 쓰는 handle의 단계가 아님). 읽은 handle을 놓아도 칸을 함께 쓰는 handle이 남으면 그 칸은 읽은 단계를 계속 맡는다.
- 맡는 그림이 여럿이면 가장 작은 읽기 단계를 쓰고 파일 크기(단계 0)는 마지막에 쓴다.
- 단계는 상자의 긴 변으로 정하고 그림의 짧은 변에 적용한다. 1920×1080 상자를 덮는 16:9 그림은 짧은 변 2048(3641×2048)로 읽는다.
- backend는 `LoadImageFile(path, fit)` 하나만 재정의한다(경로만 받는 형태는 `fit = {}`의 wrapper). 시험 가짜는 fit을 무시하고 파일 크기로 읽어도 된다.

용량:

- 페이지(descriptor 블록) 하나에 이미지 64개다. 넘으면 새 페이지를 만든다.
- 텍스처 descriptor 힙의 블록 영역은 4,096칸(64칸 블록 64개)이다. 파일 이미지, 픽셀 이미지, 메시 재질, 글자 아틀라스가 함께 쓴다.
- 렌더 타깃은 따로 둔 256칸에서 한 칸씩 쓴다(다 차면 블록 하나). 둘 다 없으면 만들지 않고 이유를 돌려준다.
- 렌더러에서 놓지 않은 이미지는 엔진 종료까지 남는다. `ScreenVisual2DManager`의 그림은 마지막 `ImageLease`(참조 수를 세는 RAII image handle)가 끝날 때 놓인다. 쓰는 양은 [PerformanceStatistics.md](PerformanceStatistics.md)의 블록·렌더 타깃 칸에 나온다.

`ImageLease`(`ScreenVisual2DManager`가 참조 카운트를 세는 RAII 이미지 핸들):

- `TryLeaseImage(path, fit)`·`LeaseImage(path, fit)`·`LeasePixelImage(w, h, rgba8)`은 이동 전용 `ImageLease`를 돌려준다.
  같은 경로와 단계의 `ImageLease`는 같은 handle이고 하나마다 참조 카운트를 하나 센다. 마지막 `ImageLease`가 끝나면
  (소멸·`Reset`·이동 대입) 그림을 놓는다.
- 복사할 수 없다. 그래서 한 참조를 두 번 놓을 수 없다. 이동한 쪽은 비고 아무것도 놓지 않는다.
- sprite는 `Get()`의 handle 값만 가진다. 그 그림을 그리는 노드는 `ImageLease`보다 먼저 사라지거나 그림을 바꾼다
  (`ImageLease` 멤버를 Canvas handle보다 먼저 선언하면 Canvas가 먼저 소멸한다). 어기면 그 packet은 그리지 않고
  `Visual2DRenderSystem::UnknownImageDraws()`가 센다. 시험은 0을 기대한다.
- 빈 handle에는 `ImageLease`를 만들지 않는다(빈 `ImageLease`가 된다).
- `LeaseAlias(path, target)`는 이동 전용 `ImageAliasLease`를 돌려준다. 살아 있는 동안 그 경로의 모든 단계 등록이 target이고
  target의 참조를 하나 갖는다. 끝나면 별칭이 지워져 경로가 다시 자기 파일을 연다. 이미 등록·별칭이 있는 경로이거나 target이
  이 관리자의 살아 있는 `ImageLease`가 아니면 빈 별칭이다.
- `ImageLease`는 관리자를 움직이는 스레드(Scene 스레드)에서만 만들고 옮기고 끝낸다. 관리자보다 먼저 끝난다(`ScreenCanvasHandle`과 같다).
- `Shutdown`은 그때 살아 있던 `ImageLease` 수를 `LeasesLeftAtShutdown()`에 남긴다(관리자보다 오래 산 수명 오류).
  실행 중이 아닌 관리자의 `Shutdown`(두 번째 호출, 소멸자)은 그 값을 지우지 않는다.
  `Shutdown` 뒤에 끝난 `ImageLease`는 다시 `Initialize`한 뒤에도 아무것도 하지 않는다. 만든 실행(세대)을 기억하고
  렌더러가 같은 handle 값을 다시 내줘도 새 그림의 참조 카운트를 건드리지 않는다.
- `LeaseCount(handle)`·`LiveLeases()`는 진단과 시험용이다.

놓기:

- `Visual2DRenderSystem::ReleaseImage(handle)`는 파일 이미지와 픽셀 이미지를 놓는다. 알 수 없는 handle은 무시한다.
  `ScreenVisual2DManager`에는 놓는 함수가 없다. 마지막 `ImageLease`가 끝날 때(참조 수 0) 경로 cache 항목을 지우고 렌더러에서 놓는다.
- 놓은 경로의 다음 로드는 새 handle이다(보관한 그림이 답해도). handle 값은 다시 쓰지 않는다.
- 놓은 handle을 가리키는 packet은 아무것도 그리지 않는다.
- 놓은 칸은 GPU가 그 칸을 샘플링할 수 있는 마지막 프레임(기록 중인 프레임, 없으면 마지막으로 제출한 프레임)을 끝낸 뒤에만 다시 쓴다.
  프레임 fence의 완료 값(`Renderer/FrameFence`)을 칸이 필요할 때 읽어 알고, 기다리지 않는다. 그래서 최소화로 렌더링이 멈춰도 칸이
  돌아온다. 이 fence는 프레임의 제출만 signal한다. 큐 전체를 기다리는 `WaitForGpu`는 다른 fence를 써서, 기록 중인 프레임이 끝난 것으로
  보이지 않는다. 빈 칸이 있으면 새 블록을 잡지 않으므로
  블록 수는 동시에 살아 있거나 보관한 이미지 수를 따른다. 열 수 없는 파일은 칸을 쓰지 않는다. 읽는 중이거나 읽지 못한
  그림의 칸은 그 handle을 놓을 때 같은 방식으로 돌아온다(읽는 중이면 읽기를 취소).
- 놓은 칸의 텍스처 메모리는 그 칸을 다음 이미지가 쓸 때 해제된다.

놓인 그림 보관(`EngineConfig::releasedImages`, 기본은 보관 안 함):

- 마지막 handle이 놓인 파일 이미지의 칸을 한도(`ReleasedImageLimits`: 장 수와 바이트) 안에서 보관한다. 같은 파일을 다시 로드하면
  읽지 않고 그 칸에 새 handle을 준다. handle, `ImageLease`, 관리자의 참조 수는 보관을 모른다.
- 한도를 넘으면 가장 오래 안 쓴 칸부터 놓는다. 한도보다 큰 그림 하나와 픽셀 이미지는 보관하지 않는다. 텍스처가 자기 파일의
  그림이 아닌 칸(읽히기 전에 놓인 그림, 다른 경로 아래 들어간 대체 그림)도 보관하지 않는다.
- 바이트는 칸의 모든 밉 단계를 더한다. 한 칸을 여러 handle이 함께 썼어도 한 번만 센다. 한도를 넘겨 놓은 칸의 메모리도 다음 이미지가
  그 칸을 쓸 때 해제된다.
- 보관한 칸은 읽은 단계를 기억하고 그 단계가 맡는 요청에 답한다(위 표). 살아 있는 그림이 맡으면 그것이 먼저다.
- 파일이 바뀌면 보관한 그림을 쓰지 않는다. 디코드하기 직전의 파일 크기와 수정 시각(`TextureInfo::fileStamp`)을 지금 값과 비교해
  다르거나 파일이 없으면 그 경로의 바뀐 단계를 모두 놓는다. 파일 조회는 보관 중인 경로를 로드할 때만 한 번이고 파일을
  열지 않는다. 크기와 수정 시각이 모두 같은 교체는 알아채지 못한다. 살아 있는 그림은 비교하지 않는다.
- 새 페이지가 필요한데 남은 descriptor 블록이 4개 이하이면, GPU가 다 쓴 가장 오래된 보관 칸에 읽는다. 블록은 페이지가 반납하지 않으므로
  보관이 더 쓰는 블록은 한도 장 수 ÷ 64(올림)까지다.
- 렌더러 종료는 보관을 비운다. `Visual2DRenderSystem::ReleasedImages()`가 장 수·바이트·읽지 않고 답한 횟수를 준다.
- 순서·한도·비교는 `Rendering/ReleasedImageCache`가 맡는다. D3D12·파일·프레임을 모르고, 생성자 밖에서 할당하지 않는다.
  칸·프레임 fence·파일 조회는 렌더러가 맡는다.

검증: `PhantomCore.Collision.Tests.exe --file-images`·`--image-leases`, CPU 테스트 `ReleasedImageCacheTests`·`ImageReadQueueTests`([Testing.md](Testing.md)).

## 픽셀 이미지

`Visual2DRenderSystem::CreatePixelImage(width, height, rgba8)`는 CPU가 만든 RGBA8 픽셀로 이미지를 만든다.
`ScreenVisual2DManager::LeasePixelImage`는 그 이미지의 `ImageLease`를 돌려준다. 많은 사각형으로 그리던 그림을 텍스처 한 장으로 바꿀 때 쓴다.

- 입력은 위 행부터 정확히 `width * height * 4`바이트이고 복사한다. 크기가 0이거나, 한 변이 16384를 넘거나, 바이트 수가 다르면 이유를 돌려주고 아무것도 만들지 않는다.
- 결과는 `std::variant<ImageHandle, std::string>`이다. handle은 파일 이미지와 똑같이 쓴다.
- 동시에 `MaxPixelImages`(128)개까지다. 놓은 칸도 GPU가 다 쓸 때까지 센다. 자리가 없으면 이유를 돌려준다.
- 엔진 스레드(Initialize·Update·Render)에서 만들고 `ReleaseImage`로 놓는다([이미지 캐시](#이미지-캐시)).
- 픽셀을 바꾸려면 새 이미지를 만들고 이전 것을 놓는다.
- 텍스처가 없는 backend(테스트용 가짜)는 빈 handle을 돌려준다. 호출자는 다른 방법으로 그린다.

검증: `PhantomCore.Collision.Tests.exe --pixel-images`([Testing.md](Testing.md)).

## 캔버스 이미지

`Visual2DRenderSystem::CreateCanvasImage(canvas, width, height)`는 Canvas를 렌더 타깃에 한 번만 그려 이미지로 만든다.
`ScreenVisual2DManager::LeaseCanvasImage`는 그 이미지의 `ImageLease`를 돌려준다. 사각형 수천 개로 된 그래프처럼 부분이 많고
거의 바뀌지 않는 그림에 쓴다. 매 프레임 그리는 것은 이미지 한 장이다.

- Canvas는 부른 때 읽는다. 바로 지워도 된다. 그림은 다음 프레임에서 그 이미지를 보일 수 있는 Canvas보다 먼저 그린다.
- 그림이 바뀌면 새 이미지를 만들고 이전 것을 놓는다.
- Canvas의 논리 크기가 이미지 전체에 맞는다. 화면에 1:1로 두려면 크기를 화면 픽셀로 계산해 정수 픽셀 자리에 둔다.
- 바탕은 투명하고, 반투명한 부분은 Canvas를 바로 그린 것과 같은 색이 된다(채널마다 1 안).
- Canvas 안의 파일 이미지는 미리 준비된 것이어야 한다. 읽는 중인 이미지는 그림에서 빠진다.
- 이미지마다 렌더 타깃 칸 하나를 쓴다([용량](#이미지-캐시)). 크기가 0이거나 한 변이 16384를 넘거나 칸이 없으면 이유를 돌려주고 아무것도 만들지 않는다.
- 놓으면 그 이미지를 그리던 프레임을 GPU가 끝낸 뒤 텍스처도 놓는다.
- 텍스처가 없는 backend(테스트용 가짜)는 빈 handle을 돌려준다. 호출자는 부분을 직접 그린다.

검증: `PhantomCore.Collision.Tests.exe --canvas-images`([Testing.md](Testing.md)).

## 입력 소유권

`Visual2DInputRouter`는 Canvas마다 하나를 둔다([입력과 Z-Order](Visual2DArchitecture.md#입력과-z-order)).
여러 Canvas 사이의 우선순위는 Scene이 정한다.

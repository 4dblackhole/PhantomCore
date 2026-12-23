# Visual2D 성능·소유권 지침

Visual2D의 비용이 어디서 나오고 GPU 자원을 누가 소유하는지에 관한 계약이다.
노드 모델·좌표·입력은 [Visual2DArchitecture.md](Visual2DArchitecture.md),
렌더러 수명·이미지 캐시는 [Visual2DRendererLifecycle.md](Visual2DRendererLifecycle.md)에 있다.

## 곡면 입력 가속

- `MeshUvVisual2DSurface`는 생성할 때 Shape를 복사하고 메시 로컬 BVH를 한 번 만든다. 대상은 정적 삼각형 메시다.
- `Raycast`는 할당하지 않는다. Surface의 world transform을 바꿔도 BVH를 다시 만들지 않는다.

## Update 순회 수명

Update와 Router의 `Process`는 순회마다 할당하지 않고, 삭제 경로는 `noexcept`다. 추가·삭제 시점과 예외 계약은
[Update 중 트리 변경과 콜백 오류](Visual2DArchitecture.md#update-중-트리-변경과-콜백-오류)에 있다.

## Canvas 크기와 화면 원점

- `Visual2DCanvas`는 전체 화면일 필요가 없다. HUD 전체는 기본 `FixedHeight` Canvas와 `SetViewportSize`,
  독립 패널은 콘텐츠 크기의 `Fixed` Canvas를 쓴다.
- 패널의 화면 위치는 루트 노드를 옮기지 않고 `SubmitScreen`의 `screenOrigin`으로 정한다.
  `screenOrigin`은 패널 좌상단의 Win32 픽셀이다.
- 입력에도 같은 `screenOrigin`을 `MapScreenPointer`에 넘긴다. 중앙 원점 Y-up Canvas 좌표로 바꿔 준다.
- `MapScreenPointer`는 물리 viewport 밖의 점만 거부한다. Canvas 밖이지만 화면 안인 좌표는 돌려준다
  (capture 중인 드래그와 release가 끊기지 않게). capture가 없을 때 Canvas 밖을 막을지는 Scene이 정한다.

## 두 단계 Z-Order

1. `SubmitScreen(..., canvasZOrder)`의 Z 오름차순으로 Canvas를 합성한다. 같은 Z는 제출 순서다.
2. Canvas 안에서는 트리와 `ZIndex` 순서로 그린다([입력과 Z-Order](Visual2DArchitecture.md#입력과-z-order)).

- 뒤쪽 Canvas의 노드는 `ZIndex`가 높아도 앞쪽 Canvas의 노드보다 앞에 나올 수 없다.
  입력도 앞쪽 Canvas부터 검사해야 표시와 맞는다.
- 화면 요소는 깊이를 쓰지 않는다. 월드 깊이 검사에 쓰는 Canvas Z만 31로 제한하고, 합성 정렬은 전체 Z 값을 쓴다.
- 연속된 같은 종류(사각형, 같은 이미지 페이지, 글자)만 한 draw로 묶는다. 종류가 교차하면 draw 수가 는다.

## GPU 자원 소유권

렌더러와 Canvas의 소유 관계는 [소유 관계](Visual2DRendererLifecycle.md#소유-관계)에 있다.

### 파일 이미지 읽기

`Visual2DRenderSystem::LoadImageFile(path, fit)`와 `ScreenVisual2DManager::TryLeaseImage(path, fit)`는 파일의 헤더만 읽고
handle을 바로 돌려준다. 픽셀은 worker 스레드가 디코드하고 렌더러가 프레임마다 나눠 업로드한다.

- handle과 크기(`GetImageSize`)는 바로 있다. 크기는 헤더와 크기 단계로 계산한다(`Texture/ImageFileDecoding`의
  `ReadImageFileHeader`·`DecodedExtentOf`). 그래서 배치는 그림을 기다리지 않는다.
- 업로드되기 전의 그림은 아무것도 그리지 않는다(`UnknownImageDraws`는 세지 않음). 살아 있는 그림이나 보관한 그림이 그 단계를
  맡으면 읽지 않고 첫 프레임부터 그린다. 보관한 그림은 파일이 그대로일 때만 맡는다
  ([필요 크기로 읽기](Visual2DRendererLifecycle.md#이미지-캐시)).
- `ImageStatus(handle)`(`ScreenVisual2DManager::GetImageStatus`)는 `ImagePreparation::Pending`, `Ready` 또는 읽지 못한 이유를
  돌려준다. 그림이 모두 있어야 넘어가는 화면(로딩)과 다음 그림이 준비됐을 때만 바꾸는 화면만 묻는다. 나머지는 그냥 그린다.
- worker(`Texture/ImageReadQueue`)는 스레드 하나이고 요청한 순서로 읽는다. 경로와 픽셀만 갖고 장치와 렌더러 상태는 만지지 않는다.
  끝난 픽셀이 128 MiB 쌓이면 렌더러가 가져갈 때까지 다음 읽기를 시작하지 않는다.
- 업로드는 프레임을 시작할 때 한다. 한 프레임에 2 ms까지 쓰고, 그 안에 시작한 그림은 끝낸다(프레임마다 한 장은 올림).
  그 프레임의 그리기부터 그 그림이 나온다. 최소화한 창은 프레임을 그리지 않지만 엔진 루프가 같은 몫을 올린다
  (그림을 기다리는 로딩 화면이 최소화 중에도 끝남).
- 읽기 전에 마지막 handle을 놓으면 그 읽기를 취소한다. 기다리던 읽기는 디코드하지 않고 디코드 중이던 결과는 버린다.
- 열 수 없는 파일(없음, 헤더를 읽을 수 없음)은 바로 이유를 돌려주고 아무것도 쓰지 않는다. 헤더는 읽혔는데 디코드에서 실패하면
  (읽기 전에 지워진 파일 등) handle은 남고 `ImageStatus`가 이유를 준다. 그 그림은 그리지 않고, 엔진이 기록
  (`IEngineDiagnosticSink::OnEngineRecord`) 한 줄을 남긴다.
- 대체 파일: `LoadImageFile(path, fit, fallback)`·`TryLeaseImage(path, fit, fallback)`. path를 열 수 없으면 fallback을 대신
  읽어 그 handle을 준다. path가 디코드에서만 실패하면 path의 handle이 fallback의 그림을 보인다(읽힌 뒤 크기는 fallback의 것).
  둘 다 안 되면 path의 이유다. 대체 파일은 읽기를 시작한 요청의 것이다. 이미 있거나 읽는 중인 그림을 함께 쓰는 요청은
  자기 fallback과 무관하게 그 그림을 쓴다. `ScreenVisual2DManager`는 그 그림을 path로 등록해 다음 `TryLeaseImage(path)`가 파일을 다시
  시도하지 않는다. `LeaseRegistered(path, fit)`는 이미 등록된 경로에만 `ImageLease`를 주고 파일을 읽지 않는다.
- `FinishImageLoads()`는 읽는 중인 그림을 모두 기다려 한 번에 업로드한다. 지금 완전한 프레임이 필요한 도구와 시험이 쓴다.
  게임은 로딩 화면 뒤에서 `ImageStatus`를 묻는다.
- backend(시험 가짜 포함)는 `LoadImageFile(path, fit)` 하나만 재정의하면 된다. 바로 읽는 backend는 기본 구현을 쓴다:
  대체 파일은 차례로 시도, 상태는 늘 `Ready`, `FinishImageLoads`는 아무것도 하지 않음.
- 같은 경로와 단계의 요청은 읽는 중에도 같은 handle이다. 그 단계를 맡는 읽기가 진행 중이면 작은 단계 요청은 그 칸을 빌려
  함께 준비된다.
- 요청을 맡을 그림을 고르는 순서: 텍스처가 있는 살아 있는 그림 → 보관한 그림 → 읽는 중인 그림 → 새로 읽기.
  지금 그릴 수 있는 것을 먼저 쓴다. 읽기에 실패한 그림은 빌려주지 않고, 다른 단계 요청은 파일을 다시 읽는다.
- D3D12 텍스처 한 변(16384)이나 8192×8192 화소(RGBA8 256 MiB)를 넘는 그림은 비율을 지켜 디코드하면서 줄인다.
  요청 단계가 더 작으면 그 크기로 줄인다. `GetImageSize`는 줄인 크기다.
- 줄일 때 알파가 있을 수 있는 그림은 16비트 프리멀티플라이 RGBA로 바꾼 뒤 줄이고(Fant, WIC가 부동소수로 섞음) 직선 알파
  RGBA8로 바꾼다. 투명 픽셀의 색이 가장자리에 섞이지 않고, 옅은 픽셀(알파 8 등)이 색조를 잃지 않는다.
  알파가 없는 그림은 줄인 뒤 바꾼다(JPEG 디코더가 버릴 픽셀을 읽지 않음).
- 축소기가 내주는 형식은 입력과 다를 수 있다(부동소수·BGRA). 마지막 변환이 늘 업로드할 RGBA8로 맞춘다.
- `TextureManager`의 `TryLoadTextureSet`·`TryAppendTexture`·`TryReplaceTexture`(메시 재질)는 부른 스레드에서 디코드·줄이기·
  사슬·업로드를 한다.
- `ScreenVisual2DManager::LeaseAlias(path, target)`는 그 경로의 등록을 이미 있는 그림으로 대신한다
  (디코드되지 않는 파일의 대체 그림). 모든 `fit`의 등록이 별칭을 받는다. 어떤 단계로든 이미 등록되었거나 별칭이 있는 경로면
  비어 있다. 소유는 [이미지 캐시](Visual2DRendererLifecycle.md#이미지-캐시)의 `ImageAliasLease`다.

### 스레드

이미지 로드·추가·상태 조회, 타깃 생성, GPU pass는 렌더러를 초기화한 스레드(Initialize·Update·Render)에서 부른다.
다른 스레드의 요청은 계약 위반(`FailContract`)이다. 마지막 handle 해제는 어느 스레드에서 해도 된다.

### 텍스처와 descriptor

- 업로드는 이미지별로 GPU를 기다리지 않는다. 다음 프레임까지 불러온 그림의 복사를 한 묶음(`Texture/TextureUploadQueue`)에
  모으고, 렌더러가 프레임을 제출하기 바로 전에 한 번에 제출한다. 같은 큐라서 그 프레임의 그리기는 복사 뒤에 실행된다.
  이유: 명령 할당자·목록과 업로드 버퍼를 만드는 비용이 작은 그림의 복사보다 훨씬 크다.
- 묶음은 명령 목록 하나와 4 MiB 업로드 버퍼를 함께 쓴다. 4 MiB보다 큰 그림은 자기 크기의 버퍼를 쓴다. 완료 fence까지 업로드
  버퍼, 쓰는 세트, 교체된 텍스처를 보관하고, 끝나면 명령 목록 3개와 4 MiB 버퍼 2개까지 다시 쓴다.
- 묶음이 64 MiB가 되거나 세트 8개를 붙잡으면 프레임을 기다리지 않고 제출한다. 이유: 프레임을 그리지 않는 동안(최소화한 창)
  버퍼와 세트의 SRV 블록이 쌓이지 않는다.
- `TextureSet`은 64칸 SRV 블록 하나를 빌리고 마지막 참조가 없어지면 반환한다. 프레임 참조가 GPU fence까지 블록을 잡으므로
  사용 중인 descriptor는 재사용되지 않는다.
- 블록은 64개다(`TextureManager::DescriptorUsage`). 모두 빌려 있으면 새 `TextureSet`은 예상할 수 있는 실패다:
  `TryCreateTextureSet`·`TryLoadTextureSet(s)`와 Visual2D `CreatePixelImage`·`LoadImageFile`이 이유를 돌려주고 실행은
  계속된다. 기존 세트에 추가·교체하는 것은 블록을 새로 빌리지 않는다. 렌더 타깃은 단일 descriptor 256개를 먼저 쓰고,
  그것도 블록도 없으면 `CreateRenderTargetTexture`·`CreateCanvasRenderTarget`이 이유를 돌려준다(`SubmitPlane`의 패널은
  [그리지 않고 다시 시도](Visual2DArchitecture.md#월드-평면-canvas)).
- 다른 `TextureManager`나 이전 세대의 `TextureSet`에 추가하면 계약 위반(`FailContract`)이다.
- 파일에서 디코드한 텍스처는 1×1까지 작은 단계(밉맵)를 함께 갖는다(`TextureInfo::mipLevels`, `Rendering/ImageMipChain.h`).
  디코드한 스레드가 디코드 직후 CPU에서 만든다(파일 이미지는 worker). 각 단계는 앞 단계를 덮는 면적의 평균이고, 색은 알파로 가중해
  평균한 뒤 직선 알파로 저장한다(투명 픽셀이 가장자리에 색을 보태지 않음). 알파가 모두 0인 칸은 아래 색의 단순 면적
  평균을 둔다(알파 블리드한 스킨 그림의 투명 가장자리 색이 작은 단계에서도 남아 어두운 테가 생기지 않음).
  두 변이 짝수면 정수 2:1 경로, 아니면 가중 일반 경로다. 값은 저장된 값 그대로(sRGB 변환 없음)
  평균하고 가장 가까운 정수로 반올림한다. GPU 메모리는 그림마다 약 1/3 늘고 SRV는 하나 그대로다. 샘플러는
  삼선형이라 작게 그린 그림은 그 크기에 가까운 단계를 읽는다.
- 픽셀 그림(`CreatePixelImage`·`TryCreateTextureSet` 등)·렌더 타깃·글리프 아틀라스는 단계가 하나다(자주 바뀌거나
  그릴 크기로 만든다).
- 추가는 같은 handle과 기존 슬롯을 유지한다. `Info()`가 돌려준 참조는 추가 뒤 무효일 수 있다.
- `TextureSet`, `RenderTargetTexture`, `GpuMesh`, `MaterialTemplate`은 메타데이터와 수명만 공개한다.
  D3D12 자원은 내부 구현이 소유하고, 프레임이 잡은 참조가 GPU fence까지 유지한다.

### draw 목록

- `SubmitScreen`은 draw 목록을 복사해 보관한다
  ([여러 Canvas와 오프스크린 패스](Visual2DRendererLifecycle.md#여러-canvas와-오프스크린-패스)).
  Canvas 수와 packet 수가 늘지 않는 프레임은 새로 할당하지 않는다.
- clip 밖의 primitive는 텍스트 shaping과 instance 생성 전에 거른다. Canvas 트리의 수집 비용은 남으므로
  큰 목록은 Client가 보이는 항목만 만든다.
- `DrawPacket::content`는 `RectanglePacket`, `ImagePacket`, `TextPacket`, `RectangleBatchPacket` 가운데 하나다.
- `ImagePacket::quarterTurns`는 그림을 화면에서 시계 방향으로 90°씩 돌린다(4로 나눈 나머지). `bounds`는 돌린 뒤 덮는
  사각형이고, 홀수 번이면 그림의 가로가 `bounds`의 세로로 놓인다. `uvScale`·`uvOffset`이 고른 부분을 돌린다.
  renderer는 사각형을 `bounds`의 중심에서 돌려 그리므로 셰이더와 instance 크기는 그대로다. 0이면 이전과 같다.
- 글자는 내용·스타일·배치 영역이 바뀔 때만 shaping한다. 색·transform·clip·offset 변경은 배치를 재사용한다
  ([배치 유지와 Visual2D 계약](TextRendering.md#배치-유지와-visual2d-계약)).
- `RectangleBatchPacket`은 불변 사각형 목록(`shared_ptr<const vector<RectanglePrimitive>>`)을 공유한다.
  게시한 뒤 내용을 바꾸지 않는다. CPU 복사를 줄일 뿐 GPU primitive 수나 draw call은 줄이지 않는다.
  사각형과 텍스트가 교차하면 묶음을 나눠 그리기 순서를 지킨다.
- packet을 직접 다루는 renderer는 `ForEachDrawPrimitive`(paint 순서, 할당 없음)와 `DrawPrimitiveCount`를 쓴다.

## Client 경계

- 엔진: Canvas 트리, 입력 라우팅, Surface, D3D12 배치, 텍스처 업로드.
- Client: 패널의 크기·이미지·문구·동작, 여러 Canvas 사이의 입력 우선순위.

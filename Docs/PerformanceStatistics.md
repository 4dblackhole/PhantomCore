# 성능 통계

`Run`이 1초마다 새 표본을 `UpdateContext::performance`(`std::optional<PerformanceStatistics>`)로 준다.
첫 구간이 끝날 때까지는 비어 있다. 필드 선언과 주석은 `Engine/Core/Client/IGameClient.h`에 있다.

| 필드 | 뜻과 읽는 법 |
| --- | --- |
| `framesPerSecond`, `updatesPerSecond` | 구간의 렌더 프레임 수, `Update` 호출 수(초당, 반올림) |
| `drawCallsPerFrame`, `peakDrawCallsPerFrame` | 프레임당 draw call의 평균과 최대 |
| `peakDescriptorHeapBindsPerFrame` | 한 프레임의 최대 `SetDescriptorHeaps` 수. 1(텍스처를 안 읽으면 0)이어야 한다 |
| `textureDescriptorBlocks` / `...BlockCapacity` | 텍스처 힙의 64칸 블록 중 쓰는 수 / 전체(64). 텍스처 묶음·메시 재질 묶음·글자 아틀라스가 쓴다. 다 차면 새 묶음을 못 만든다 |
| `renderTargetDescriptors` / `...Capacity` | 렌더 타깃이 쓰는 칸 / 전체(256). 다 차면 그다음 렌더 타깃은 블록 하나를 쓴다 |
| `longestLoopSeconds` | 가장 길었던 메인 루프 한 바퀴. 초당 횟수로는 안 보이는 한 번의 끊김을 보여 준다 |
| `graphicsMemoryUsageBytes`, `graphicsMemoryBudgetBytes` | 이 프로세스의 그래픽 메모리와 Windows가 허용하는 양. 어댑터에 물을 수 없으면 둘 다 0. 사용량이 예산을 넘으면 그리기가 느려진다 |
| `textAtlasPages` | 화면 글자 아틀라스의 장 수(한 장 1024×1024, 기본 한도 16장) |
| `textGlyphRasterizations`, `textAtlasEvictions` | 구간 동안 새로 구운 글자 수, 비운 아틀라스 장 수. 화면이 멈춰 있는데 구간마다 0이 아니면 아틀라스가 모자란 것이다([TextRendering](TextRendering.md)) |
| `measurementIndex` | 표본마다 1씩 는다. Client는 이 값이 바뀔 때만 표시를 고친다 |

- draw call 하나는 mesh·text·Visual2D 백엔드가 기록한 `DrawInstanced`/`DrawIndexedInstanced` 하나다(render texture 패스 포함).
  GPU 시간이 아니라 기록 횟수다. `D3D12Renderer`의 `FrameDrawRecorder`가 센다.
- 파이프라인과 텍스처 페이지가 같은 연속 primitive는 draw 하나로 묶인다. 그래서 이 수는 그리기 순서가 사각형·그림·글자를
  얼마나 번갈아 섞는지를 보여 준다.
- 글자 수치는 화면 글자(`D3D12Renderer`의 `TextRenderSystem`)의 것이다.
- 엔진은 키를 묶거나 덮개를 그리지 않는다. 표시는 Client가 정한다. `SceneGameClient`의 루트 Client용 hook
  (`OnClientInitialized`, `OnClientUpdated`, `OnClientRendered`, `OnClientShuttingDown`)에서 표본을 읽고 그린다.
- Client는 표본을 보관했다가 문제가 났을 때 직전 상황으로 남길 수 있다([엔진 진단 기록](EngineDiagnostics.md)).

검증: `PhantomCore.Collision.Tests --draw-statistics`(묶인 사각형 Canvas 하나가 프레임당 draw 하나), `--heap-binds`.

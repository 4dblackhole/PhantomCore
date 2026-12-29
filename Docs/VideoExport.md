# 영상 파일 만들기

화면과 소리를 실시간으로 녹화하지 않고 만드는 세 부분이다. 서로를 모르고, Client가 시각을 정해 잇는다.

| 부분 | API | 소스 |
| --- | --- | --- |
| 창 밖에 그리기 | `IOffscreenRenderer`(`EngineServices::offscreen`) | `Core/Rendering/OffscreenRendering.h`, `D3D12Renderer` |
| 소리를 파일용으로 섞기 | `AudioOutputBackend::Offline` | `Audio/System`, `Audio/Backend/PhantomAudio` |
| MP4 쓰기 | `VideoFileWriter` | `Core/Video` |

## 창 밖에 그리기

- `RenderImage(크기, 바탕색, draw)`가 프레임 하나를 창 대신 자기 그림에 그리고 `std::shared_future<FrameImage>`를 준다.
  `draw`는 `IGameClient::Render`와 같은 `RenderContext`를 받는다. 창과 같은 경로로 그리므로 그 크기의 창과 픽셀까지 같다.
- `Update`에서 부른다. 프레임이 열린 `Render` 안에서 부르거나 크기가 0이면 계약 위반이다. 창이 최소화돼도 그린다.
- 창 프레임과 같은 프레임 링을 쓴다. 그림은 뒤의 프레임(창이나 창 밖)이나 `Finish`에서 완료된다.
- 같은 크기로 이어 부르면 대상을 다시 쓴다. `Finish`는 GPU를 기다려 모든 그림을 완료하고 대상과 쉬는 readback 버퍼를 놓는다.
- 화면을 이루는 Canvas는 `ScreenVisual2DManager`를 하나 더 만들어 둔다. 이미지는 창의 관리자와 함께 쓴다
  (`Initialize(images, 크기)`). 따로 두면 같은 이미지를 한쪽이 놓을 때 다른 쪽의 그림까지 해제된다.
- 창보다 큰 그림은 이미지를 그 크기로 읽어야 선명하다. 이미지 크기는 Client가 정한다.

### 그림(`FrameImage`)과 readback 버퍼

- `FrameImage`는 GPU가 그림을 복사해 둔 readback 버퍼를 그대로 읽는다. CPU 메모리로 다시 복사하지 않는다
  (`RenderContext::ReadImage`의 `RgbaImage`는 복사본이다. [ImageReadback](ImageReadback.md)).
- 픽셀은 `RgbaImage`와 같은 RGBA 8비트다. 행은 `RowBytes()`마다 시작하고 `Width() * 4`바이트보다 길 수 있다. `Row(행)`이 한 행의 픽셀을 준다.
- 그림이 버퍼를 쥔다. 그림의 마지막 복사본(`shared_future`)을 놓으면 버퍼가 엔진으로 돌아가고 같은 크기의 다음 프레임이 다시 쓴다.
  어느 스레드에서 읽고 놓아도 된다.
- 프레임은 아무 그림도 쥐지 않은 버퍼만 쓴다. 쉬는 버퍼가 없을 때만 새로 만든다. 그래서 그림을 읽는 쪽보다 빨리 그리는 호출자는
  다음 프레임을 그리기 전에 기다린다(`VideoFileWriter::TakesFrame`).
- 쉬는 버퍼는 `IOffscreenRenderer::MaxIdleImageBuffers`개까지 둔다. 더 돌아오면 놓는다. 다른 크기를 그리기 시작하면 앞 크기의 버퍼를 놓는다.
- `Finish` 뒤에 돌아온 버퍼는 두지 않고 놓는다. 모든 그림은 엔진이 끝나기 전에 놓는다(그림이 그래픽 장치의 메모리를 쥐고 있다).
- 장치를 잃어도 완료된 그림은 읽을 수 있다. GPU가 끝내지 못한 프레임의 그림은 `get`이 예외를 던진다.
- `ImageBuffers()`는 그림이 쥔 버퍼 수(`held`), 쉬는 버퍼 수(`idle`), 지금까지 만든 수(`made`)를 준다. 진단과 시험용이다.
- 자기 픽셀로 그림을 만들려면 `FrameImage(RgbaImage)`를 쓴다. 픽셀이 `width * height * 4`바이트가 아니면 계약 위반이다.

## 소리를 파일용으로 섞기

- `Offline`인 `AudioSystem`은 `Update`를 부를 때마다 부른 스레드에서 한 블록(`dspBufferLength`)을 스테레오로 섞어
  `AudioConfig::mixObserver`에 준다. 실제 시간과 상관없이 부르는 만큼 빨리 간다. 소리를 내는 `AudioSystem`과 함께 둘 수 있다.
- `CaptureClockSnapshot`의 QPC 값은 실제 시각이 아니라 섞은 소리의 길이다. 그래서 스냅샷으로 시각을 정하는 코드는 그대로 동작한다.
- 즉시 재생은 다음 블록에서 시작한다. 블록이 짧을수록 정확하다(48 kHz에서 64샘플 = 1.3 ms).
- 뒤에서 나눠 푸는 음원(`StreamAsyncBuffered`)은 푸는 속도가 따라오지 못할 수 있으므로 통째로 푸는 방식을 쓴다.
- `allowNoSoundFallback`을 끈다. 켜면 실패했을 때 실제 시간으로 가는 `NoSound`가 된다.

## MP4 쓰기

- `VideoFileWriter`가 자기 스레드에서 Windows의 H.264·AAC 인코더(Media Foundation)로 쓴다. 그래픽카드 인코더는 쓰지 않는다.
- 프레임(`AddFrame`, 두 그림을 섞는 `AddMixedFrame`)과 소리(`AddSound`, 스테레오)를 재생 순서대로 준다. 한 프레임의 소리를 그 프레임보다
  먼저 준다. `TakesFrame`이 false면 기다린다(대기 프레임 `MaxWaitingFrames`). 파일이 끝난 뒤(실패 포함)에는 늘 true이고 준 프레임은 버린다.
- 소리는 스테레오 frame 단위로 준다. 샘플 수가 홀수면 계약 위반이다.
- 완료된 그림(`VideoPicture`: `std::shared_future<FrameImage>`)만 받는다. 프레임을 쓰고 나면 그 그림을 놓는다.
  크기는 `VideoFileSettings::size`와 같아야 한다. H.264는 짝수 크기만 담으므로 홀수 변은 마지막 줄을 버린다.
- 색은 영상 범위(16~235)이고 세로 720 이상이면 BT.709, 그보다 작으면 BT.601이다. Windows 인코더가 어느 쪽인지 파일에 적지 않아
  재생기가 이 관례로 고르기 때문이다. 소리는 AAC 192 kbps다.
- 뒤 프레임을 참조하는 프레임(B-frame)을 쓰지 않는다. 쓰면 그림이 소리보다 한 프레임 늦게 시작한다.
- 같은 폴더의 임시 파일(`.이름.tmp`)에 다 쓴 뒤 이름을 바꾼다. 있는 파일은 덮어쓰지 않고 실패한다. 취소하거나 `End` 없이 놓으면 임시 파일을 지운다.
- `Result`는 끝날 때까지 비어 있다. 실패는 HRESULT와 단계(`step`, 영어)로 알린다.
- Windows N 판은 Media Feature Pack이 없으면 `Start Media Foundation`이나 인코더 단계에서 실패한다.

## 검증

`--offscreen-frames`, `--offline-audio`, `--video-files`([Testing](Testing.md#장치-통합-테스트)).

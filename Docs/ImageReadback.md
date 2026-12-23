# 프레임 이미지 읽기와 저장

`RenderContext::ReadImage()`는 현재 프레임의 최종 렌더링 결과를 `std::shared_future<RgbaImage>`로 요청한다.

## 결과와 호출 시점

- `IGameClient::Render`가 받은 context에서 렌더 스레드로 부른다.
- 요청 뒤에 제출한 그리기도 포함한 프레임 끝의 결과다. 창 밖의 프레임은 [VideoExport](VideoExport.md#창-밖에-그리기)다.
- 같은 프레임에서 여러 번 부르면 같은 결과를 공유한다.
- `RgbaImage`는 `width`, `height`, `pixels`를 소유한다. 픽셀은 왼쪽 위부터 행 순서의 RGBA 8비트이고 행 padding이 없다
  (`pixels[(y * width + x) * 4 + channel]`). 색 공간 변환을 하지 않는다.
- 완료된 이미지는 엔진이 소멸한 뒤에도 future와 함께 유효하다.

```cpp
capture = context.ReadImage(); // Render 안에서 요청

// 이후 Update 또는 Run 반환 뒤에 확인
if (capture.valid() && capture.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
{
    const PhantomCore::RgbaImage& image = capture.get();
}
```

## 완료와 오류

- 요청한 프레임을 제출한 뒤, 이후 프레임이나 resize·종료의 GPU 대기에서 완료된다. 캡처 때문에 GPU 대기를 더하지 않는다.
- `Render`/`Update`에서는 future를 기다리지 말고 준비 여부만 본다(기다리면 렌더 루프가 멈춰 완료되지 않는다).
- 정상 종료에서는 `Client::Shutdown` 전에 완료된다.
- 열린 프레임이 아닌 context의 요청은 계약 위반(`FailContract`)이고, 자원 할당 실패는 호출할 때 예외를 던진다.
- 요청 뒤 프레임 제출이 취소되거나, 복사가 끝나기 전에 장치를 잃거나, CPU 읽기가 실패하면 future의 `get()`이 예외를 던진다.
  장치를 잃으면 fence 대기가 GPU가 끝난 것처럼 돌아오므로 그때 끝나는 프레임은 그리지 않은 것으로 본다.

## 검증(프레임 읽기)

`PhantomCore.Collision.Tests`의 `--image-readback`. `--text-pixels`와 `--texture-lifetime`도 이 API로 픽셀을 확인한다
([Testing.md](Testing.md)).

## 프레임을 PNG 파일로 저장

`RenderContext::SaveImageFile(path)`는 그 프레임의 최종 결과를 PNG로 쓰라고 요청하고 `std::shared_ptr<const ImageFileSave>`를
돌려준다. 공유 소유는 엔진의 쓰기 스레드가 결과를 채우고 호출자가 읽기 때문이다.

- `Render`에서 부른다. `ReadImage`와 같은 복사 시점(프레임 끝)과 같은 fence를 쓰고 GPU 대기를 더하지 않는다.
- 렌더 루프는 복사 명령만 기록한다. readback 메모리 읽기와 PNG 인코딩은 엔진의 쓰기 스레드 하나가 한다.
  readback 버퍼는 하나를 남겨 두었다가 같은 크기의 다음 요청에 다시 쓴다. 크기가 바뀌면 새로 만든다.
- 요청부터 쓰기 끝까지 `MaxPendingFrameImageFiles`(4)개까지 받는다. 넘으면 아무것도 읽지 않고 바로 `Busy`로 끝난 결과를 준다.
- `Finished()`를 막지 않고 확인한 뒤 `Result()`를 읽는다.

| `ImageFileOutcome` | 뜻 |
| --- | --- |
| `Saved` | 파일을 썼다 |
| `Failed` | 쓰지 못했다. `errorCode`는 실패한 단계의 HRESULT(예: `0x80070070` 디스크 가득 참, `0x80070005` 접근 거부, `0x800700B7` 파일이 이미 있음), `step`은 그 단계(영어, 로그용) |
| `Cancelled` | 요청한 프레임이 제출되지 않았다(크기 변경, 장치 손실, `Render` 실패) |
| `Busy` | 한도를 넘었다 |

파일 쓰기(`SaveImageFile(const RgbaImage&, path)`도 같다):

- 24비트 PNG다. 알파는 버린다(WIC, 색 공간 변환 없음).
- 없는 부모 폴더를 만든다. 같은 폴더의 `.<파일 이름>.tmp`에 다 쓴 뒤 이름을 바꾼다. 경로에 파일이 있으면 바꾸지 않고
  `Failed`(`0x800700B7`)다. 실패하면 임시 파일을 지운다.
- 예상할 수 있는 실패(디스크 가득 참, 권한 없음, 파일 있음)는 결과 값이다. 예외를 던지지 않는다.
- 쓰기 스레드는 엔진이 끝날 때 남은 파일을 다 쓰고 끝난다. 아직 제출되지 않은 요청은 `Cancelled`로 끝난다.
  `Run`이 돌아오면 모든 결과가 끝나 있다.
- 열린 프레임이 아닌 context의 요청은 `ReadImage`처럼 계약 위반(`FailContract`)이다.

검증: `--image-files`, CPU 테스트의 `ImageFileEncodingTests`. 렌더 루프 비용은 `--image-file-timing <폭> <높이>`로 잰다.

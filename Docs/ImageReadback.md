# 프레임 이미지 읽기

`RenderContext::ReadImage()`는 현재 프레임의 최종 렌더링 결과를 `std::shared_future<RgbaImage>`로 요청한다.

## 결과와 호출 시점

- `IGameClient::Render`가 받은 context에서 렌더 스레드로 부른다.
- 요청 뒤에 제출한 그리기도 포함한 프레임 끝의 결과다. 오프스크린 대상 읽기는 없다.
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
- 열린 프레임이 아닌 context의 요청과 자원 할당 실패는 호출할 때 예외를 던진다.
- 요청 뒤 프레임 제출이 취소되거나 CPU 읽기가 실패하면 future의 `get()`이 예외를 던진다.

## 검증

`PhantomCore.Collision.Tests`의 `--image-readback`. `--text-pixels`와 `--texture-lifetime`도 이 API로 픽셀을 확인한다
([Testing.md](Testing.md)).

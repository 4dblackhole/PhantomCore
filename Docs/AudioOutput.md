# 오디오 출력과 Client 소유 Clip

`AudioSystem`(`Engine/Audio/System/AudioSystem.h`)은 출력 API·장치·mixer 설정을 다루는 backend-neutral 서비스다.
FMOD 타입은 `Engine/Audio/Backend/Fmod` 안에만 있다. 재생·버스·효과·PCM은 [AudioPlayback.md](AudioPlayback.md)에 있다.

## FMOD system 수명

- `FmodAudioBackend`는 `FMOD::System` 하나만 소유한다. 임시 probe system을 만들지 않는다.
- sample rate와 DSP buffer는 `System::init` 전에만 정할 수 있다(FMOD 제약).
- 장치 열거는 초기화 성공 뒤, 현재 output에 대해서만 한다. ASIO 목록은 ASIO가 활성 output이 된 뒤에만 만든다.

## Output API와 driver 선택

- `RequestedOutput()`은 요청(`Automatic`, `Wasapi`, `Asio`, `NoSound`, `Offline`), `ActiveOutput()`은 FMOD가 고른 실제 output이다.
- `OutputDrivers()`는 정보를 읽은 driver와 그 index다. 읽지 못한 driver는 Debug Output에 `[PhantomCore.Audio]`를 남기고 뺀다.
- `ActiveDriverIndex()`는 쓰는 장치가 없으면 비어 있다. `AudioConfig::driverIndex`가 비면 기본 장치를 쓴다.
- `SetOutputBackend()`는 같은 FMOD system에서 output을 바꾼다. 요청이 지금과 같으면 아무것도 하지 않는다.
  성공했을 때만 driver 목록을 다시 읽는다. 이미 로드한 clip은 그대로 쓴다.
- `SetOutputDriver()`는 캐시한 목록으로 index를 검증한다. 목록을 다시 읽지 않는다.
- fallback은 `AudioSystem::Initialize`의 정책이다. backend는 받은 요청만 실행한다.
  ASIO 실패 → WASAPI 기본 장치(`fallBackToWasapi`) → NoSound(`allowNoSoundFallback`). 둘 다 기본 true다.
- `Offline`은 장치 없이 `Update`마다 한 블록만 섞는 output이다([VideoExport](VideoExport.md#소리를-파일용으로-섞기)). fallback으로 고르지 않는다.
- 장치 목록이 바뀌면 다음 `Update`가 목록을 다시 읽는다. 쓰던 장치(이름으로 찾음)가 있으면 유지하고(index는 바뀔 수 있음),
  없으면 driver 0(시스템 기본 장치)으로 바꾼다. 어느 경우든 엔진 기록에 `audio: …` 한 줄을 남긴다
  (`AudioSystem::TakeRecords` → `IEngineDiagnosticSink::OnEngineRecord`).

## Sample rate와 DSP buffer

- `AudioConfig::sampleRate`가 비면 output driver의 선호값을 쓴다. 값을 주면 8000~192000 Hz다.
- `dspBufferLength`(기본 256)와 `dspBufferCount`(기본 4)는 FMOD software mixer의 buffer다.
  오디오 인터페이스 제어판의 ASIO/USB buffer는 바꿀 수 없다.
- 실제값은 `SampleRate()`, `DspBufferLength()`, `DspBufferCount()`, `EstimatedDspLatencyMilliseconds()`로 읽는다.
- `SetSampleRate()`와 `SetDspBufferSize()`는 FMOD system을 다시 초기화한다. 실패하면 이전 설정으로 복구한다.
  Client 소유 clip·voice·bus·effect가 하나라도 살아 있으면 거절한다(재초기화가 native handle을 무효화하기 때문이다).

## Client 소유 sound 수명

- `AudioSystem::LoadSound`는 RAII `AudioClip`을 `std::unique_ptr`로 돌려준다. 실패하면 그 대신 이유를 돌려준다.
- Client가 clip의 수명을 관리한다. `AudioSystem`은 `RetireClip`/`DiscardClip`으로 넘겨받은 clip만 잠시 보관한다.
- 엔진 종료 뒤 늦게 파괴되는 clip은 해제된 FMOD system을 참조하지 않는다.

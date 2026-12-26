# 오디오 출력과 Client 소유 Clip

`AudioSystem`(`Engine/Audio/System/AudioSystem.h`)은 출력 API·장치·mixer 설정을 다루는 backend-neutral 서비스다.
FMOD 타입은 `Engine/Audio/Backend/Fmod` 안에만 있다. 재생·버스·효과·PCM은 [AudioPlayback.md](AudioPlayback.md)에 있다.

## FMOD system 수명

- `FmodAudioBackend`는 `FMOD::System` 하나만 소유한다. 임시 probe system을 만들지 않는다.
- sample rate와 DSP buffer는 `System::init` 전에만 정할 수 있다(FMOD 제약).
- 장치 열거는 초기화 성공 뒤, 현재 output에 대해서만 한다. ASIO 목록은 ASIO가 활성 output이 된 뒤에만 만든다.

## Output API와 driver 선택

- `RequestedOutput()`은 요청(`Automatic`, `Wasapi`, `Asio`, `NoSound`, `Offline`, `WasapiExclusive`), `ActiveOutput()`은 실제 output이다.
- `WasapiExclusive`는 장치를 혼자 쥔다(그 장치에서 다른 프로그램의 소리가 나지 않고, Windows의 프로그램 음량이 닿지 않는다).
  이름으로 요청할 때만 열린다.
  - PhantomAudio: 쥐지 못하면 `Wasapi`가 대신 재생하고 `RequestedOutput()`은 그대로다(`ActiveOutput()`이 `Wasapi`). 잃었을 때와
    다시 쥐는 때의 규칙은 라이브러리의 [System](../Dependencies/PhantomAudio/Docs/System.md#출력과-장치)에 있다.
  - FMOD: 그런 output이 없어 이유와 함께 거절한다. 시작할 때는 아래 fallback으로 간다.
  - `SetExclusiveOutputHeld(false)`는 요청을 둔 채 장치를 놓는다(그동안 `Wasapi`로 재생). `true`로 다시 쥔다. 놓고 쥘 때마다 장치를
    다시 열어 소리가 잠깐 끊기고 clip·voice는 이어진다. 다른 output을 요청한 동안과 FMOD에서는 아무것도 바꾸지 않는다.
- `OutputDrivers()`는 정보를 읽은 driver와 그 index다. 읽지 못한 driver는 Debug Output에 `[PhantomCore.Audio]`를 남기고 뺀다.
- `ActiveDriverIndex()`는 쓰는 장치가 없으면 비어 있다. `AudioConfig::driverIndex`가 비면 기본 장치를 쓴다.
- `SetOutputBackend()`는 같은 FMOD system에서 output을 바꾼다. 요청이 지금과 같으면 아무것도 하지 않는다.
  성공했을 때만 driver 목록을 다시 읽는다. 이미 로드한 clip은 그대로 쓴다.
- `SetOutputDriver()`는 캐시한 목록으로 index를 검증한다. 목록을 다시 읽지 않는다.
- `UseDefaultOutputDriver()`는 고른 장치를 놓고 기본 장치로 간다. FMOD는 driver 0(그때의 시스템 기본 장치)으로 바꾸고 그 뒤 기본 장치가
  바뀌어도 따라가지 않는다. PhantomAudio는 그때부터 기본 장치를 따라간다.
- fallback은 `AudioSystem::Initialize`의 정책이다. backend는 받은 요청만 실행한다.
  ASIO·WasapiExclusive 실패 → WASAPI 기본 장치(`fallBackToWasapi`) → NoSound(`allowNoSoundFallback`). 둘 다 기본 true다.
- `Offline`은 장치 없이 `Update`마다 한 블록만 섞는 output이다([VideoExport](VideoExport.md#소리를-파일용으로-섞기)). fallback으로 고르지 않는다.
- 장치 목록이 바뀌면 다음 `Update`가 목록을 다시 읽는다. 쓰던 장치(이름으로 찾음)가 있으면 유지하고(index는 바뀔 수 있음),
  없으면 driver 0(시스템 기본 장치)으로 바꾼다. 어느 경우든 엔진 기록에 `audio: …` 한 줄을 남긴다
  (`AudioSystem::TakeRecords` → `IEngineDiagnosticSink::OnEngineRecord`).

## Sample rate와 DSP buffer

- `AudioConfig::sampleRate`가 비면 output driver의 선호값을 쓴다. 값을 주면 8000~192000 Hz다.
- `dspBufferLength`(기본 256)와 `dspBufferCount`(기본 4)는 FMOD software mixer의 buffer다.
  오디오 인터페이스 제어판의 ASIO/USB buffer는 바꿀 수 없다.
- 실제값은 `SampleRate()`, `DspBufferLength()`, `DspBufferCount()`, `EstimatedDspLatencyMilliseconds()`로 읽는다.
- `dspBufferLength`는 요청이다. `DspBufferLengths()`가 지금 output이 요청한 대로 여는 길이를 알려 준다: `least`부터 `step`씩 `most`까지
  (`Opens(frames)`). `own`은 `AudioOwnDspBufferLength`(0)가 여는 길이다. FMOD는 어떤 길이든 받고 자기 길이가 없어(`own` 0)
  0을 거절한다. PhantomAudio는 장치가 받는 길이와 장치의 기본 버퍼를 알려 준다.
- `ChangesDspBufferWhilePlaying()`이 참이면(PhantomAudio) `SetDspBufferSize()`가 살아 있는 clip·voice·bus 아래에서 output을 다시
  열고 clock이 이어진다. 거짓이면(FMOD) 아래 규칙대로 거절한다.
- `SetSampleRate()`와 `SetDspBufferSize()`는 FMOD system을 다시 초기화한다. 실패하면 이전 설정으로 복구한다.
  Client 소유 clip·voice·bus·effect가 하나라도 살아 있으면 거절한다(재초기화가 native handle을 무효화하기 때문이다).

## PhantomAudio 백엔드

자체 믹서와 출력은 별도 저장소 PhantomAudio에 있다(서브모듈 `Dependencies/PhantomAudio`). 엔진은 그 공개 헤더 `PhantomAudio.h`와
`PhantomAudio.lib`만 쓰고, 라이브러리의 타입은 `Engine/Audio/Backend/PhantomAudio` 밖으로 나오지 않는다.
`AudioSystem`의 기본 백엔드는 FMOD다. 이 백엔드를 쓰는 방법과 FMOD와 다른 점은 [AudioPlayback](AudioPlayback.md#phantomaudio-백엔드)에 있다.
결정은 [ENG-06.3~06.15](Decisions.md#eng-06-visual2d와-오디오)이다.

| 것 | 있는 곳 |
| --- | --- |
| 섞는 규칙, 믹서 스레드, voice·bus·명령 큐 | PhantomAudio [Mixer](../Dependencies/PhantomAudio/Docs/Mixer.md) |
| 출력(WASAPI 공유, `NoSound`, `Offline`), stream이 바뀔 때의 timeline | PhantomAudio [Output](../Dependencies/PhantomAudio/Docs/Output.md) |
| 장치 따라가기, `NoSound`가 대신 서기, sample rate, 기록 | PhantomAudio [System](../Dependencies/PhantomAudio/Docs/System.md) |
| 엔진 계약(`IAudioBackend`·clip·voice·bus)으로 잇기, clock 추정 | 엔진 `Backend/PhantomAudio` |
| 디코드, 속도 변환, 칸 단위 읽기 | 엔진 `Decode`, `Processing`(FMOD 백엔드와 함께 쓴다) |

엔진이 잇는 방식:

- `AudioConfig`를 라이브러리의 `Config`로 옮겨 `System`을 시작한다. `dspBufferLength`가 블록 길이다
  (`AudioOwnDspBufferLength`는 라이브러리의 `DeviceBlock`이다). `dspBufferCount`는 값만 기억한다(라이브러리는 버퍼 길이를 스스로 정한다).
- clip은 디코드한 PCM을 라이브러리에 넘기고(`PcmMemory`), 라이브러리는 복사하지 않고 그 자리에서 읽는다. clip을 놓고 마지막 voice가
  끝난 뒤, 또는 백엔드가 끝날 때 라이브러리가 돌려주면 그때 메모리를 푼다.
- 라이브러리가 블록마다 알리는 시각과 clock(`BlockObserver`)을 엔진의 `AudioMixerClockEstimator`가 받는다. clock이 멈춘 블록은 넣지 않는다.
  stream의 종류에 맞는 섞는 방식(`AudioMixerWakes`)은 기록을 새로 시작할 때 알린다([하나의 DSP 기준 타임라인](AudioPlayback.md#하나의-dsp-기준-타임라인)).
- 라이브러리의 `ClockEpoch`가 오르면(stream이 시작했거나 clock이 기다렸다) 추정기의 기록을 새로 시작한다. 백엔드는 라이브러리를 부른
  직후마다(`Update`, output·driver·rate·buffer 변경) 이것을 확인한다.
- 라이브러리의 기록(`TakeRecords`)은 엔진 기록으로 간다. 라이브러리의 계약 위반은 프로그램의 `ReportContractFailure`로 간다.

## Client 소유 sound 수명

- `AudioSystem::LoadSound`는 RAII `AudioClip`을 `std::unique_ptr`로 돌려준다. 실패하면 그 대신 이유를 돌려준다.
- Client가 clip의 수명을 관리한다. `AudioSystem`은 `RetireClip`/`DiscardClip`으로 넘겨받은 clip만 잠시 보관한다.
- 엔진 종료 뒤 늦게 파괴되는 clip은 해제된 FMOD system을 참조하지 않는다.

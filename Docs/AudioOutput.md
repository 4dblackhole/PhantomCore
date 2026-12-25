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

## 자체 믹서와 출력

FMOD를 거치지 않는 믹서(`Engine/Audio/Mixer/AudioMixer.h`)와 출력(`Engine/Audio/Output/AudioOutput.h`)이다.
`AudioSystem`의 기본 백엔드는 FMOD다. 이 믹서와 출력을 백엔드로 쓰는 방법과 FMOD와 다른 점은
[AudioPlayback](AudioPlayback.md#자체-믹서-백엔드)에 있다. `PhantomCore.h`로 직접 쓸 수도 있다. 결정은 [ENG-06.3~06.14](Decisions.md#eng-06-visual2d와-오디오)이다.

### 출력이 믹서를 부른다

- 출력(`IAudioOutput`)은 장치를 열고(`Open`) 실제로 연 값(`AudioOutputStream`: sample rate, 블록 길이, 버퍼 길이, 장치 index,
  시계를 따르는지 `realTime`)을 돌려준다.
- 요청(`AudioOutputRequest`)에 sample rate가 있으면 그 rate의 stream을 열거나 이유와 함께 실패한다. 장치의 rate가 다르면 출력이 변환한다
  (WASAPI 공유: Windows의 변환). sample rate가 비면 장치의 rate로 연다.
- `Start(source)` 뒤에는 출력의 스레드가 블록마다 `IAudioOutputSource::Render(block)`을 부른다. 믹서(`AudioMixer`)가 그 source다.
- `Render`는 lock·할당·대기를 하지 않고 블록을 모두 채운다.
- `Open`·`Start`·`Update`·`Stop`·`Close`는 Client 스레드에서 부른다. `Stop`이 돌아온 뒤에는 `Render`가 불리지 않는다.
- `Update`는 장치 목록이 바뀐 것(`devicesChanged`)과 장치를 잃은 이유(`lost`)를 돌려준다. 잃으면 소유자가 닫고 다시 연다.

블록(`AudioOutputBlock`)마다 출력이 주는 값:

| 값 | 뜻 |
| --- | --- |
| `samples`, `frames` | 채울 stereo float 프레임(interleaved, `frames * 2`개) |
| `skippedFrames` | 앞 블록 뒤로 장치가 낼 소리 없이 지나간 프레임 수. 믹서가 그만큼 먼저 건너뛴다. `Start` 뒤 첫 블록은 0 |
| `performanceCounterTicks` | 이 블록을 요청한 QPC 시각 |
| `latencyFrames` | 이 블록을 요청한 때부터 첫 프레임이 스피커에서 나기까지의 프레임 수(장치 버퍼에 쌓인 것과 장치의 지연). NoSound는 자기 버퍼에 쌓인 길이, Offline은 0 |

장치 없는 출력:

| 출력 | 만드는 함수 | 섞는 곳 | 기본값 | 건너뜀 |
| --- | --- | --- | --- | --- |
| Offline | `CreateOfflineAudioOutput` | `Update`를 부른 스레드, `Update`마다 한 블록 | 48000 Hz, 블록 256 | 없음 |
| NoSound | `CreateNoSoundAudioOutput` | 자기 스레드, 시스템 시계의 속도로 | 48000 Hz, 블록 10 ms, 버퍼 100 ms | 스레드가 버퍼보다 오래 멈추면 그 사이 |

NoSound는 버퍼를 가진 장치처럼 군다(`AudioOutputPacer`). 깰 때마다 재생된 만큼을 블록 단위로 다시 채우고, 버퍼가 비어 있던 시간은 `skippedFrames`로 알린다.

### stream이 바뀔 때

출력의 종류·블록 길이·장치를 바꾸거나 잃은 장치를 다시 열면 stream이 바뀐다. 믹서 백엔드는 timeline 하나를 이어 간다.

| 무엇 | 규칙 |
| --- | --- |
| sample rate | voice가 살아 있으면 새 stream에 믹서의 rate를 요청한다. voice와 시계가 그대로 이어진다 |
| voice가 없을 때 | Client가 요청한 rate(없으면 장치의 rate)로 연다. rate가 바뀌면 믹서가 처음부터 시작한다(시계 0) |
| `SetSampleRate` | 늘 믹서를 처음부터 시작한다. `AudioSystem`은 Client가 clip·voice·bus를 가진 동안 이 호출을 거절한다 |
| 요청과 다른 rate로 열린 출력 | 쓰지 않고 이유를 돌려준다. 쓰던 출력이 그대로 남는다 |
| 들리는 시각 | clock 값 C의 소리가 들리는 시스템 시각(QPC)은 stream이 바뀌어도, 재생 중에 장치가 지연을 바꿔도 같다(`AudioStreamHandover`). 시스템 시계로 가는 것(차트)이 소리와 어긋나지 않는다 |
| 새 stream이 늦을 때 | 바뀌는 동안 흐른 시간, 지연이 더 긴 장치: 그만큼 건너뛴다. 이어서 틀었다면 그때 들렸을 곳에서 소리가 난다 |
| 새 stream이 이를 때 | 앞 stream이 버퍼에 섞어 둔 소리는 닫을 때 버려진다(WASAPI 기본 버퍼 약 20 ms, NoSound 100 ms까지). 새 stream은 그만큼 무음을 내고 그동안 clock이 멈춘다. 지연이 더 짧은 장치로 갈 때도 같다 |
| 지연을 어림하는 첫 블록들 | 새 stream은 시작부터 확인한다(아래 "확인"). 허용 오차를 넘으면 건너뛰거나 기다리고, 그보다 작으면 두되 다음 stream은 원래 자리에 맞춘다(쌓이지 않는다) |
| 재생 중에 장치가 지연을 바꿈 | 다른 프로그램이 오디오 엔진의 주기를 바꾸면 같은 stream의 소리가 몇 ms 이르거나 늦게 옮겨 간다(`skippedFrames`는 0, 블록의 지연만 바뀐다). 확인한 뒤 같은 방식으로 건너뛰거나 기다린다 |
| 장치 시계와 시스템 시계의 느린 차이 | 맞추지 않고 따라간다(5분에 수 ms). 자리가 블록이 말하는 쪽으로 1초에 1 ms까지 움직인다 |
| 블록마다 지연이 고르지 않은 장치 | 허용 오차가 그만큼 커져, 옮겨 간 것으로 보지 않는다 |
| 계속 옮겨 가는 장치 | 재생 중에 옮겨 간 것이 최근에 4번을 넘으면 맞추지 않고 따라간다(소리가 계속 끊기지 않게). 한 번은 약 10초 동안 센다 |
| 일시정지된 voice | 그 건너뜀으로 움직이지 않는다 |
| Offline | 시계를 따르지 않으므로 앞뒤 stream 사이에 흐른 시간을 세지 않는다 |

- 블록이 들리는 시각은 `performanceCounterTicks`에 `latencyFrames`를 더한 것이다. 출력은 `Start` 뒤 첫 블록의 `skippedFrames`를 0으로 준다.
- 확인: 블록이 자리에서 허용 오차보다 멀어지면 시작한다. 그 뒤 0.125초부터 0.25초까지 블록들이 말한 어긋남의 평균이 허용 오차를 넘으면 그만큼 건너뛰거나 기다린다. 한 블록만 튄 것과 바뀐 직후의 흔들림(약 0.05초)은 걸러진다. 앞 stream을 잇는 stream은 첫 블록부터 확인한다.
- timeline의 첫 stream은 0.25초 동안 자기 블록으로 자리를 정한다(맞출 앞 stream이 없다).
- 기다린 뒤에는 clock 추정(`AudioMixerClockEstimator`)의 기록을 새로 시작한다. 멈춘 것을 모르는 기록은 추정을 멈춘 만큼 앞에 둔다.
- 엔진 기록에 한 줄을 남긴다(아래 기록 표).

| 값 | 크기 |
| --- | --- |
| 확인하는 구간 | 벗어난 뒤 0.125~0.25초 |
| 허용 오차 | 0.5 ms와, 이웃한 블록이 말한 자리의 차이 평균(최근 약 2초)의 3배 가운데 큰 쪽 |
| 자리가 따라가는 속도 | 1초에 1 ms까지 |
| 재생 중 옮겨 감을 맞추는 한도 | 최근 4번까지(한 번은 약 10초에 걸쳐 사라진다) |
| 한 번에 기다리는 길이 | 2초까지 |

### 믹서 백엔드의 출력과 장치

믹서 백엔드(`MixerAudioBackend`)는 출력을 factory(`AudioOutputFactory`)로 만든다. 엔진의 것(`CreateEngineAudioOutput`)은
WASAPI 공유·NoSound·Offline이다. `CreateMixerAudioBackendWith`는 다른 factory를 받는다(엔진 밖에서 빌드하는 출력, 시험이 조종하는 출력).

| 요청 | 여는 출력 |
| --- | --- |
| `Automatic` | 있는 장치 출력 가운데 가장 좋은 것. 지금은 WASAPI 공유 |
| `Wasapi`, `NoSound`, `Offline` | 그 출력 |
| factory가 만들지 않는 종류(`Asio`) | 이유와 함께 거절. `AudioSystem`의 fallback이 다음으로 간다 |

장치는 이름으로 구분한다(Client가 보는 목록과 같다).

| 경우 | 동작 |
| --- | --- |
| Client가 고르지 않음 | 시스템 기본 장치에서 재생하고, 기본 장치가 바뀌면 따라간다 |
| Client가 고름(`AudioConfig::driverIndex`, `SetOutputDriver`) | 그 장치가 있는 동안 거기서 재생한다. 기본 장치가 바뀌어도 그대로다. 목록에서 자리가 바뀌면 `ActiveDriverIndex`가 따라간다 |
| 재생 중인 장치를 고름 | 다시 열지 않고 고른 것으로만 적는다 |
| 고른 장치가 사라짐 | 고른 것을 잊고 기본 장치로 간다. 그 뒤로는 기본 장치를 따라간다 |
| 장치를 잃음(`lost`) | 남은 장치로 다시 연다 |
| 아무것도 열리지 않음 | NoSound가 대신 재생한다(`ActiveOutput`은 `NoSound`, `RequestedOutput`은 그대로). 소리는 들리지 않고 timeline은 이어진다 |
| NoSound가 대신하는 동안 | 장치 출력은 닫힌 채 목록과 알림을 위해 남는다. 장치 목록이 바뀔 때, 대신한 뒤 0.5·1.5·4초에, Client가 output·장치·rate·buffer를 정할 때 다시 연다 |
| 고르기·buffer 변경이 실패 | 이유를 돌려주고 재생하던 stream을 다시 연다. 고른 것은 바뀌지 않는다 |

바꾸는 순서:

| 무엇을 바꾸나 | 순서 | 실패하면 |
| --- | --- | --- |
| 쓰는 출력의 장치·블록 길이·rate | 멈춤 → 닫음 → 새로 엶 → 시작 | 재생하던 stream을 다시 연다. 그것도 안 되면 NoSound가 대신한다 |
| 다른 종류의 출력 | 새 출력을 엶 → 쓰던 출력을 멈춤 → 새 출력 시작 → 쓰던 출력을 닫음 | 쓰던 출력이 그대로 재생한다 |

- 닫고 여는 순서는 장치를 혼자 쥐는 출력(WASAPI 배제, ASIO)이 같은 장치를 다시 열 수 있는 유일한 순서다.
- 믹서 백엔드는 만들어진 스레드에서 COM apartment(STA, 엔진 주 스레드와 같은 모델)에 들어간다. 이미 다른 모델이면 그대로 둔다.
  `Initialize`·`Update`·`Shutdown`·setter와 소멸을 그 스레드에서 한다.
- 작은 버퍼로 재생하다 rate가 다른 장치로 옮기면 Windows가 변환하고 기본 버퍼가 된다(지연이 늘어난다). 믹서 백엔드는 작은 버퍼로
  돌아가려고 스스로 믹서를 다시 시작하지 않는다. voice가 없을 때 다시 열리면(장치·buffer 변경) 장치의 rate로 돌아간다.

엔진 기록(`TakeRecords`):

| 줄 | 언제 |
| --- | --- |
| `audio: playing on <장치> at … Hz, blocks of … frames, a buffer of … frames` | 장치 출력이 열릴 때마다. 장치의 rate가 다르면 `(the device runs at … Hz; the output converts)`가 붙는다 |
| `audio: the output device <장치> was lost (<이유>)` | 장치를 잃음 |
| `audio: the chosen output device <장치> is gone; …` | 고른 장치가 사라짐 |
| `audio: the output devices changed, N devices; still playing on <장치>` | 목록만 바뀜 |
| `audio: no output opened (<이유>); the sound is mixed unheard until one does` | NoSound가 대신함 |
| `audio: the output had nothing to play N times; M frames were skipped on the timeline` | 출력이 `skippedFrames`를 알림. 1초에 한 줄까지 |
| `audio: … frames passed while the output changed; the timeline moved on by them` | 새 stream이 늦어 건너뜀 |
| `audio: the new output was … frames early; it played silence while the timeline waited` | 새 stream이 일러 기다림. 기다림이 끝난 뒤 한 줄 |
| `audio: the output began to play … frames later; the timeline skipped them (N shifts on this stream)` | 재생 중에 소리가 늦게 옮겨 가 건너뜀. N은 이 stream에서 맞춘 횟수 |
| `audio: the output began to play … frames earlier; it played silence while the timeline waited (N shifts on this stream)` | 재생 중에 소리가 이르게 옮겨 가 기다림 |

### 믹서

- `Configure(sampleRate)`가 출력이 연 rate를 정한다. 시계가 0에서 다시 시작하고 voice와 fade point가 모두 사라진다. bus는 남는다.
- Client 스레드의 호출(시작·정지·음량·bus…)은 명령 큐로 가고 다음 블록의 시작에 적용된다.
- `Collect()`는 끝난 voice와 사라진 bus의 자리를 돌려받는다. update마다 한 번 부른다.
- voice와 bus의 id는 slot과 generation이다. 자리가 다시 쓰이면 옛 id는 아무것도 가리키지 않는다. 다시 시작(`RestartVoice`)한 voice는
  같은 slot의 새 id를 받는다.
- 음원(`IMixerSource`)은 voice가 끝나고 `Collect`가 그것을 볼 때까지 빌린다. `Read`가 아직 없는 프레임을 덜 주면 그 자리는 무음이고 위치는 계속 간다.

| 한도(`AudioMixerLimits`) | 기본 | 넘으면 |
| --- | --- | --- |
| voice(울림·일시정지·시작 대기) | 256 | 새 시작을 이유와 함께 거절. 울리던 소리는 그대로 |
| bus(master 제외) | 64 | 새 bus를 거절 |
| 두 블록 사이의 명령 | 4096 | 변경을 거절. 정지와 bus 파괴는 자리가 날 때 보냄 |
| bus 하나의 fade point | 64 | 새 point를 거절 |

| 동작 | 규칙 |
| --- | --- |
| 시작 | 시작 clock의 프레임부터, 시작 frame에서. clock이 없거나 지났으면 다음 블록부터 |
| 끝 | 끝 clock의 프레임은 내지 않음. 음원이 끝나면 끝 |
| 음량·mute | 64 프레임(`MixerRampFrames`)의 직선 ramp. 시작할 때의 음량은 ramp 없이 |
| 다시 시작 | 같은 음원의 다른 위치에서. 울리던 소리는 ramp 없이 끊기고 새 소리가 그 slot에서 시작. voice가 방금 스스로 끝났어도(`Collect`가 보기 전) 받아들인 다시 시작은 소리가 남. `Collect`가 끝을 본 뒤에는 거절(새 voice를 시작) |
| 정지 | 64 프레임으로 줄인 뒤 끝남 |
| 일시정지 | 64 프레임으로 줄인 뒤 멈춤. 다시 재생하면 일시정지를 받은 위치에서 64 프레임으로 돌아옴(줄어드는 동안 나간 프레임이 다시 나오므로 일시정지로 위치가 밀리지 않음) |
| 한 번도 소리 나지 않은 voice | 일시정지·재개·정지가 ramp 없이 바로 |
| pitch | voice의 pitch × 위 bus들의 pitch. 속도와 음높이가 함께 바뀜 |
| bus 파괴 | 그 아래의 voice와 bus는 master 아래에서 계속 |
| fade point | bus 음량에 곱하는 envelope. 첫 point 앞은 1, 두 point 사이는 직선, 마지막 뒤는 그 값. `ramp`면 64 프레임 앞의 값도 point가 됨 |
| 건너뜀(`skippedFrames`) | 그 블록 전부터 울리던 voice는 그만큼 앞으로. 시작 clock이 그 사이인 voice는 지난 만큼 들어간 위치에서(일시정지했다가 시작 clock을 주고 재개한 voice도 같음). clock 없이 시작하거나 재개한 voice는 건너뛴 뒤에 시작. 일시정지된 voice는 그대로. 전체 mix는 256 프레임(`MixerSkipFadeFrames`)으로 돌아옴 |

채널: mono는 양쪽에 0.707배로, stereo는 그대로 낸다. 5.1은 앞 좌우에 center와 같은 쪽 surround를 0.707배로 더하고 LFE는 뺀다.

리샘플: 음원 rate × pitch가 믹서 rate와 같으면 프레임을 그대로 옮긴다. 다르면 Kaiser 창 sinc(한쪽 12 프레임)로 읽는다.
한 출력 프레임에 음원 프레임을 하나보다 많이 읽으면(pitch를 올리거나 rate가 높은 음원) kernel을 넓혀 출력이 담지 못하는 대역을 거른다(4배까지).

## Client 소유 sound 수명

- `AudioSystem::LoadSound`는 RAII `AudioClip`을 `std::unique_ptr`로 돌려준다. 실패하면 그 대신 이유를 돌려준다.
- Client가 clip의 수명을 관리한다. `AudioSystem`은 `RetireClip`/`DiscardClip`으로 넘겨받은 clip만 잠시 보관한다.
- 엔진 종료 뒤 늦게 파괴되는 clip은 해제된 FMOD system을 참조하지 않는다.

## WASAPI 공유 출력

`WasapiSharedOutput`(`Engine/Audio/Output/Wasapi`)은 Windows의 WASAPI 공유 모드로 소리를 내는 `IAudioOutput`이다. 다른 프로그램의
소리와 함께 난다. 자체 믹서 백엔드가 쓴다([믹서 백엔드의 출력과 장치](#믹서-백엔드의-출력과-장치)). 부르는 스레드는 COM apartment에 들어가 있어야 한다.

| 파일 | 맡은 일 |
| --- | --- |
| `WasapiSharedOutput` | `IAudioOutput` 구현. 장치 목록과 열린 스트림을 소유한다 |
| `WasapiDevices` | 장치 목록, 기본 장치, 꽂고 뽑기 알림 |
| `WasapiSharedStream` | 열린 스트림 하나와 버퍼를 채우는 스레드 |
| `SharedBufferTimeline` | 건너뛸 길이(`skippedFrames`)와 지연(`latencyFrames`) 계산. 장치 없는 순수 계산 |
| `DeviceSampleWriter` | stereo float를 장치 형식으로 바꾸기. 장치 없는 순수 계산 |

### 장치

- 목록의 0번은 시스템 기본 장치다. 나머지는 Windows가 주는 순서다.
- index는 마지막으로 받은 목록의 자리다. index 없이 열면 그 순간의 기본 장치를 연다.
- `devicesChanged`는 Windows의 알림을 받은 뒤 목록을 다시 읽어, 전에 준 목록과 장치·순서·이름·형식 가운데 하나라도 다를 때만 참이다.
  기본 장치가 바뀐 것도 순서가 바뀐 것이라 알린다. 열린 스트림은 스스로 옮기지 않는다.

### 버퍼와 주파수

| 요청 | 여는 버퍼 |
| --- | --- |
| `blockFrames`가 0이거나 장치의 기본 주기(보통 10 ms) 이상 | 기본 버퍼 |
| `blockFrames`가 기본 주기보다 짧음 | 작은 버퍼(IAudioClient3). 요청을 담는, 드라이버가 허용하는 가장 짧은 주기 |
| 작은 버퍼를 드라이버가 못 하거나, 주파수 변환이 필요함 | 기본 버퍼 |

- 실제로 연 값은 `AudioOutputStream`이 알려 준다. 작은 버퍼로 열렸는지는 `blockFrames`로 안다.
- `sampleRate`가 비면 장치의 주파수로 연다. 다른 값을 주면 그 주파수로 열고 Windows가 변환한다. 작은 버퍼는 변환을 받지 않는다.

### 스레드

- Windows의 오디오 엔진은 한 주기마다 버퍼에서 한 주기만큼 가져가고 event를 울린다. 스레드는 그때 깨어 빈 만큼 `Render`로 채운다.
- 스레드는 MMCSS의 Pro Audio로 등록한다. 등록할 수 없으면 `THREAD_PRIORITY_TIME_CRITICAL`이다.
- `Render`를 부르는 길에서 lock과 할당이 없다.

### 건너뛴 길이

- WASAPI의 재생 위치는 버퍼가 비면 멈춘다. 그래서 빈 길이는 지난 주기 수로 센다:
  `지난 주기 수 × 한 주기의 프레임 − 버퍼에 남아 있던 프레임`. 엔진이 주기 단위로만 가져가므로 이 값이 실제로 난 무음의 길이다.
- 주기의 길이와 시각은 깨어날 때마다 버퍼가 줄어든 양으로 확인한다. 다른 프로그램이 같은 장치를 작은 버퍼로 열면 우리 주기도 짧아진다.
- 빈 버퍼에 쓰는 때가 주기의 경계에 가까우면(앞뒤 1 ms, 짧은 주기에서는 앞 25%·뒤 30%) 경계를 지날 때까지 기다렸다 쓴다. 어느 쪽인지 틀리면 한 주기만큼 어긋난다.
- 스레드가 버퍼 길이나 재생 위치를 읽는 도중 멈추면 그 값은 버린다. 쓰기 직전에 멈춘 길이도 센다(두 주기보다 짧으면 세지 않는다).
- `Render` 안에서 멈춘 길이는 다음 블록의 `skippedFrames`에 들어간다.
- 우리 스레드는 제때 채웠는데 Windows의 오디오 엔진이 멈춘 길이는 세지 않는다.
- 다른 프로그램이 같은 장치를 작은 버퍼로 열거나 닫아 주기가 바뀌면 재생 중인 소리가 몇 ms 이르거나 늦게 옮겨 가고, 그대로 남는다.
  `skippedFrames`에는 담기지 않는다. `performanceCounterTicks`와 `latencyFrames`로 셈한 들리는 시각에는 나타난다(바뀐 뒤 약 0.05초부터).
- `Stop`과 `Start` 사이에 흐른 시간은 세지 않는다. 다시 시작한 첫 블록의 `skippedFrames`는 0이다.

### 지연

- 버퍼에 남은 프레임, 다음 주기까지 남은 시간, 장치 쪽 지연의 합이다. 장치 쪽 지연은 `IAudioClock`의 재생 위치에서 읽는다.
- 쉬던 장치를 작은 버퍼로 열면 장치 쪽 지연이 한 주기쯤(잰 값 2.5 ms) 더 길 때가 있고, 버퍼가 처음 비면 원래 길이로 줄어든다.
  `skippedFrames`는 이 변화를 담지 않는다. 그 뒤의 소리는 줄어든 만큼 이르고, `latencyFrames`가 줄어든 값을 알린다.
- 처음 소리가 나기 전에는 두 주기로 어림한다(공유 모드의 최소). 장치가 알려 주지 않는 지연(블루투스, TV)은 들어 있지 않다.

### 형식

- float 32비트, 정수 16·24·32비트를 쓴다. 정수는 가장 가까운 값으로 반올림하고 넘치는 값은 끝값으로 막는다.
- 채널이 둘 이상이면 앞의 두 채널(앞 왼쪽·앞 오른쪽)에만 내고 나머지는 무음이다. 하나면 두 채널의 평균이다.

### 실패와 장치를 잃음

- 목록, 열기, 시작의 실패는 이유 문자열로 돌려준다. 예외를 던지지 않는다.
- 재생 중 장치가 없어지거나 꺼지거나 형식이 바뀌면 스레드가 끝나고, 다음 `Update`의 `lost`가 이유를 한 번 알린다.
  Windows가 event를 더 울리지 않아도 200 ms 안에 알아챈다.

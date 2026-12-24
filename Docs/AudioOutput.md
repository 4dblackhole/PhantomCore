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
[AudioPlayback](AudioPlayback.md#자체-믹서-백엔드)에 있다. `PhantomCore.h`로 직접 쓸 수도 있다. 결정은 [ENG-06.3~06.11](Decisions.md#eng-06-visual2d와-오디오)이다.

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
| 바뀌는 동안 흐른 시간 | 앞 stream이 넘긴 마지막 프레임이 스피커에서 끝났을 때부터 새 stream의 첫 블록이 들릴 때까지를 건너뛴다(`AudioStreamHandover`). 이어서 틀었다면 그때 들렸을 곳에서 소리가 난다 |
| 일시정지된 voice | 그 건너뜀으로 움직이지 않는다 |
| Offline | 시계를 따르지 않으므로 앞뒤 stream 사이에 흐른 시간을 세지 않는다 |

- 흐른 시간은 블록의 `performanceCounterTicks`와 `latencyFrames`로 센다. 출력은 `Start` 뒤 첫 블록의 `skippedFrames`를 0으로 준다.
- 건너뛰면 엔진 기록에 `audio: … frames passed while the output changed` 한 줄을 남긴다.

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

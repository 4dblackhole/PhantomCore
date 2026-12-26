# 예약 재생, 버스와 실시간 오디오 효과

게임 플레이가 쓰는 backend-neutral 재생 계층이다. 출력 API와 장치는 [AudioOutput.md](AudioOutput.md)에 있다.
선언은 `Engine/Audio/System`(`AudioSystem.h`, `AudioPlayback.h`, `AudioPlaybackManager.h`, `AudioMixerClock.h`),
`Engine/Audio/Decode`, `Engine/Audio/Processing`에 있다.
모든 API와 `Update`는 Client thread에서 부른다. 예상할 수 있는 실패는 반환값이 알린다.

| 호출 | 반환 |
| --- | --- |
| 무엇을 바꾸는 호출(`Stop`, `SetPaused`, `SetVolume`, `Restart`, `Initialize` 등) | `std::optional<std::string>`: 성공이면 비고, 실패면 이유 |
| 객체·값을 만드는 호출(`LoadSound`, `CreateBus`, `AddEffect`, `AudioClip::Play`, `GetDurationMicroseconds`, `AudioPlaybackManager::Play`) | `std::variant<T, std::string>`: 만든 것이나 이유 |

## 하나의 DSP 기준 타임라인

`AudioSystem::CaptureClockSnapshot()`은 같은 순간의 DSP clock, mixer sample rate, QPC tick, QPC frequency를 돌려준다.
Client는 이 값으로 리듬 타임라인을 DSP clock에 고정하고 모든 소리를 같은 clock에 예약한다.
렌더 프레임이나 Update 횟수는 예약 기준이 아니다.

- 날 DSP clock은 mixer가 깨어나는 주기(WASAPI 공유 모드 약 10 ms)의 계단으로 움직인다.
  스냅샷의 `dspClock`은 최근 mixer block 기록으로 계단을 없앤 추정값이고, 그때 `smoothed`가 true다.
- 추정값은 아무 때나 읽은 날값의 평균과 같다. 바로 낸 소리는 다음 블록에 섞여 그 자리를 얻으므로, 추정값으로 예약한 음악과의 간격이 버퍼와
  무관하게 평균 0이다. 깨어날 때 섞는 방식이 백엔드마다 달라 추정기에 알려 준다(`AudioMixerWakes`).

  | 섞는 방식 | 쓰는 곳 | 깨어난 직후 앞선 길이 |
  | --- | --- | --- |
  | `WholeBlocks` | FMOD, PhantomAudio의 `NoSound`·`Offline` | 목표에서 목표 + 한 블록까지 고르게 |
  | `PlayedFrames` | PhantomAudio의 WASAPI(공유, 배제) | 늘 목표(공유는 장치가 재생한 만큼만, 배제는 깰 때마다 정확히 한 블록을 채움) |

- 추정값은 한 mixer 안에서 줄어들지 않는다. 날값보다 최대 반 주기쯤 앞설 수 있으므로
  `SetDelay`/`startDspClock` 예약은 최소 한 mixer 주기 뒤로 잡는다.
- 스냅샷의 `outputLatencyFrames`는 섞인 프레임이 장치에서 소리 나기까지의 프레임 수다. PhantomAudio 백엔드가 출력이 알린 값을 싣고,
  FMOD 백엔드와 `Offline`은 0이다(`NoSound`는 자기 버퍼에 쌓인 길이).
- 기록이 모자라거나(0.2초 또는 깨어남 8번 미만) 낡았거나(0.1초 또는 깨어남 간격의 4배) 날값과 크게 어긋나면
  날값을 돌려주고 `smoothed`가 false다. output·driver 변경과 mixer 재시작은 기록을 새로 시작한다.
- 날값은 `AudioSystem::DspClock()`이다. 다른 backend는 `IAudioBackend::EstimateDspClock`을 재정의하지 않으면 날값을 쓴다
  (같은 계산은 공개 `AudioMixerClockEstimator`).

```cpp
PhantomCore::AudioPlaybackSettings playback;
playback.startDspClock = scheduledDspClock; // 비면 즉시 재생
playback.volume = 0.85F;
auto voice = clip->Play(playback, hitSoundBus.get()); // std::unique_ptr<AudioVoice> 또는 이유
```

- `endDspClock`이 비면 원본 끝까지 재생한다.
- `startPositionMicroseconds`는 DSP clock과 무관한 파일 위치다. 가장 가까운 원본 PCM frame으로 바꾼다.
- `AudioVoice`는 pause, stop, volume, pitch, `SetDelay`를 제어한다.
- `AudioVoice::Restart()`는 지정한 시작 위치에서 새 설정과 Bus로 다시 재생한다. 이미 끝난 Voice에는 쓸 수 없다.
  - Sample(`Sample`·`SampleAsync`)은 매번 새 native channel에서 시작한다. 믹서에서 막 끝난 channel을 되돌리면 FMOD 호출은
    모두 성공하지만 다음 update에서 풀려 들리지 않기 때문이다.
  - 스트림은 channel 하나를 그 위치로 탐색한다.
- Voice의 channel은 `SampleChannelRing` 하나가 맡는다(`SampleChannelRingSize` = 2칸과 다음 칸 index).
  - Sample의 다시 시작은 다음 칸의 옛 channel을 멈추고 그 칸에 새 channel을 넣는다(round robin). 앞 소리의 꼬리는 이어지고,
    세 번째 시작은 가장 오래된 칸을 덮는다. 스트림은 첫 칸만 쓴다.
  - 시작할 때 일시정지된 앞 칸도 멈춘다. 끊긴 꼬리가 나중에 재개되어 다시 나지 않게 한다.
  - 위치를 지정한 다시 시작은 탐색이 끝날 때까지 가장 새 칸만 멈춰 둔다. 그동안의 `SetPaused`는 앞 칸에 바로 적용하고,
    가장 새 칸에는 `Ready`에서 적용한다.
  - 새 channel을 연 뒤 다시 시작이 실패하면(끝 이상의 시작 위치 등) 그 channel을 멈춘다. 앞 꼬리는 그대로 울리고, 실패한
    시작이 칸을 하나 쓴 것으로 치므로 다음 시작은 앞 꼬리의 칸을 덮는다.
  - pause·stop·volume·pitch는 모든 칸에 적용한다. 이미 끝난(FMOD가 놓았거나 빼앗은) channel은 건너뛰고, 살아 있는 channel이
    거절한 오류만 돌려준다. 울리는 channel이 하나도 없는 Voice의 호출은 오류다. `SetDelay`와 준비 상태는 가장 새 칸이다.
  - `SoundingChannels()`는 지금 울리는 channel 수, `IsPlaying()`은 하나라도 울리는지다.
  - 링은 받은 시작을 그대로 한다. 같은 믹서 주기에 같은 소리를 두 번 시작하지 않는 것은 호출자의 규칙이다.
  - channel handle은 빌린 것이다. FMOD가 channel을 소유하고 끝나면 놓는다. handle은 호출마다 FMOD system이 살아 있는지 먼저 본다.
- `SampleChannelRing<Channel>`은 백엔드와 무관한 공개 템플릿이고 `SampleChannel` concept(Stop, IsPlaying, IsPaused,
  SetPaused, SetVolume, SetPitch)을 지키는 handle을 받는다. FMOD handle과 테스트의 가짜 handle이 같은 계약을 컴파일 때 지킨다.
- Voice 객체를 버리면 울리던 channel도 멈춘다(링의 RAII). 끝까지 울리려면 Voice를 들고 있는다.
  `AudioPlaybackManager`는 재생이 끝날 때까지 Voice를 들고 있다.
- Voice는 Clip의 native sound를 빌린다. Clip은 그 Voice가 파괴될 때까지 살아 있어야 한다.

## 비동기 위치 준비

`Play`/`Restart`의 성공은 요청 수락이다. 비동기 탐색이 끝났다는 뜻이 아니다.

- `AudioVoice::PreparationState()`는 `Loading`, `Ready` 또는 실패 이유를 돌려주고 준비를 진행한다.
- 호출자는 paused Voice를 들고 매 Update에서 확인한다. `Ready`가 되면 새 clock snapshot으로 `SetDelay`하고 unpause한다.
  준비 중 `SetPaused(false)`는 준비 완료까지 미뤄진다.
- 탐색 중 새 요청은 이전 탐색이 끝난 뒤 최신 목표로 이동한다.
- `AudioPlaybackManager::Update`도 준비를 진행한다. 직접 만든 Voice는 준비가 끝날 때까지 들고 확인한다
  (준비 중 Voice를 버리는 fire-and-forget은 지원하지 않는다).
- 파일 끝 이상의 시작 위치는 오류다. 끝 미만인데 반올림으로 끝 frame이 되면 마지막 유효 frame으로 제한한다.

## 로드 방식과 Clip 정리

| `AudioLoadMode` | 동작 |
| --- | --- |
| `Sample`, `Stream` | 동기 로드. 짧은 히트사운드는 `Sample`, 긴 음악은 `Stream` |
| `SampleAsync`, `StreamAsync` | worker에서 디코딩한다 |
| `StreamAsyncAccurate` | `StreamAsync` + 정확한 길이·PCM seek(VBR) |
| `StreamAsyncBuffered` | 위와 같되 긴 음원을 칸 두 개로 나눠 푼다 |

- `AudioClip::Poll()`만 비동기 로딩을 진행한다. `Loading`, `Ready`, `Playing` 또는 실패 이유(이하 Failed)를 돌려준다.
  `Ready`에서 재생한다.
- `GetDurationMicroseconds`는 마지막 `Poll`의 상태만 읽는다. 원본 길이이고, 준비 전·실패 뒤에는 빈 값과 이유다.
- `Loading`/`Playing`인 Clip을 해제하면 native I/O나 mixer를 기다릴 수 있다. 아래 함수로 놓는다(Voice를 먼저 정지).
  - `AudioSystem::RetireClip(shared_ptr)`: 소유를 넘긴다. `AudioSystem::Update`가 `Ready`/Failed가 되면 해제한다.
  - `AudioClip::CancelLoading()`: worker의 디코딩·변환을 PCM 블록 사이에서 멈춘다.
  - `AudioSystem::DiscardClip(shared_ptr)`: 마지막 소유자이면 `CancelLoading`하고 retire한다. 다른 소유자나 Voice가 있으면
    로딩을 그대로 둔다. 예외를 던지지 않는다.
  - `AudioSystem::ReleaseRetiredClips()`: retire된 Clip을 다음 `Update`를 기다리지 않고 지금 해제한다. native 작업과
    backend가 자기 스레드에서 없애는 원본(파일을 읽는 블록)이 끝날 때까지 기다린다. 돌아오면 그 Clip들의 파일이 닫혀
    있어 바로 지우거나 바꿀 수 있다. Voice나 다른 소유자가 가진 Clip은 그대로 열려 있다.
- 취소된 Clip은 `Ready`가 되지 않는다. worker가 멈출 때까지 `Loading`, 그 뒤 Failed("PCM source loading was cancelled.")다.
  worker가 이미 끝났어도 `Poll`이 결과를 게시하기 전이면 Failed로 끝난다.
- `CancelLoading`은 native sound를 연 뒤와 Failed인 Clip에는 false를 돌려주고 아무것도 하지 않는다. 되풀이해 불러도 true다.
- 취소는 예외를 쓰지 않는다. Clip을 그냥 해제하면 소멸자가 worker를 기다리므로 Client thread에서는 취소 뒤 retire한다.
- 런타임의 retire는 비차단이다. 시스템 종료와 `ReleaseRetiredClips`만 기다릴 수 있다.
- Clip의 큰 PCM과 블록 원본은 backend의 `BackgroundRelease` 스레드에서 해제한다(주 스레드가 수십 ms 멈추지 않게).
  `IAudioBackend::FinishReleases`가 그때까지 넘긴 것이 모두 없어질 때까지 기다린다.

### `StreamAsyncBuffered`

긴 음원을 6분짜리 칸 두 개(`PcmBlockStream`)로 푼다. 상수는 `PcmBlockStream`에 있다.

- 첫 칸(360초, 짧은 음원은 전체)을 모두 풀면 `Ready`다. 다음 칸은 60초에 걸쳐 고르게 채운다.
- 칸 밖으로 이동하면 그 자리의 2초를 풀면 준비되고 나머지는 고르게 채운다. 새 칸은 그 자리의 10초 앞부터 담는다.
  그동안 Voice는 멈춰 있고 `PreparationState`가 `Loading`이다.
- 칸 밖 이동은 그 자리까지 다시 푼다. MP3는 30초마다 기억한 지점부터, OGG는 처음부터다
  (디코더의 seek는 통째로 푼 것과 샘플이 어긋나 쓰지 않는다).
- 재생하는 샘플은 통째로 푼 것과 같다. 길이는 파일에 적힌 값이라 조금 길 수 있고 그 부분은 무음이다.
- MP3·OGG가 아닌 음원, 길이가 적혀 있지 않은 음원, 1배가 아닌 `PrepareTimeStretch`는 통째로 푼다.
- 칸 길이는 `AudioConfig::streamBlockSeconds`다(시험에서만 줄인다).
- 샘플이 모자라 무음이 나간 횟수는 Clip을 놓을 때 `AudioSystem::TakeRecords`로 알린다.
- 파일의 reader를 만드는 함수는 `AudioConfig::streamReaderOpener`다. 비어 있으면 `OpenSeekablePcm`이다
  (시험에서만 바꾼다: 원하는 자리에서 디코딩이 멈추는 reader를 준다).

음원은 열린 뒤에도 로딩이 멈출 수 있다(디코딩되지 않는 데이터, 칸을 담을 메모리 부족). 그 뒤는 이렇다.

| 호출 | 결과 |
| --- | --- |
| `PcmBlockStream::Current` | `PcmFormat` 대신 이유를 준다. `Available`은 false, `Read`는 0이다 |
| `AudioClip::Poll`, `GetDurationMicroseconds` | 이유를 준다 |
| `AudioClip::Play` | 새 Voice를 만들지 않고 이유를 준다 |
| 재생 중이던 Voice | 그 순간부터 무음이다. 이미 푼 부분도 재생하지 않는다 |
| Voice의 `Restart`·`PreparationState` | `Loading`에 머물지 않고 이유를 준다 |
| Clip을 놓을 때 | `AudioSystem::TakeRecords`에 `a streamed sound stopped loading: <이유>` 한 줄. 파일 경로는 넣지 않는다 |

## SceneGameClient 공통 재생 관리

`SceneGameClient::AudioPlayback()`은 Client 전체 수명의 `AudioPlaybackManager`를 준다.
Scene factory에 `std::ref(AudioPlayback())`로 넘긴다. Scene 전환은 재생을 멈추지 않는다.

```cpp
auto loaded = services.audio.LoadSound(path, PhantomCore::AudioLoadMode::Stream);
if (auto* const clip = std::get_if<std::unique_ptr<PhantomCore::AudioClip>>(&loaded))
{
    const auto played = AudioPlayback().Play(std::move(*clip), {}, nullptr);
    if (const auto* const id = std::get_if<PhantomCore::AudioPlaybackId>(&played))
        static_cast<void>(AudioPlayback().Stop(*id));
}
```

- `Play`는 Voice, Clip, 선택적 Bus를 재생이 끝나거나 정지될 때까지 보관한다. 재사용되지 않는 ID를 돌려주고,
  시작하지 못하면 이유를 돌려준다.
- `FindVoice`의 포인터는 빌린 참조다. `Stop`, `StopAll`, 이후 `Update`, 끝난 channel을 교체한 `Restart`가 무효로 만든다.
  저장하지 말고 ID로 다시 조회한다.
- `Restart`는 아직 울리는 Voice를 다시 시작하고(Sample은 새 channel), 다 끝났거나 탈취된 Voice는 같은 ID 아래 새 Voice로 교체한다.
  살아 있는 channel의 오류는 그대로 돌려준다.
  - 살아 있는 Voice를 다른 Bus로 다시 시작하면 앞 시작의 Bus도 Voice가 끝날 때까지 보관한다(링과 같은 round robin으로
    `SampleChannelRingSize`개). 앞 꼬리는 자기 Bus의 음량·효과로 끝까지 울린다.
- `Update`는 끝난 재생을 정리한다. 일시정지했거나 예약된 Voice는 유지한다.
  `SceneGameClient`는 이것을 최대 500 Hz로 부른다(입력 시각·DSP 예약 정밀도와 무관).
- `Stop`이 실패하면 그 재생을 계속 관리한다. `StopAll`은 best-effort로 모두 정지하고 놓는다.
  `SceneGameClient::Shutdown`이 Scene 정리 뒤에 부른다.
- Bus의 부모와 따로 만든 Effect는 호출자가 유지한다.
- 파일 경로, bus 이름, 리듬 시간의 DSP 변환은 Client 정책이다. 관리자는 파일을 찾거나 캐시하지 않는다.

## Mixer bus

- `AudioSystem::CreateBus(name, parent)`는 Client 소유 `AudioBus`를 만든다. `parent`가 `nullptr`이면 Master 아래다.
- 버스는 volume, pitch, mute, DSP clock fade point(`AddFadePoint`, `ClearFadePoints`)를 제공한다.
  fade point는 DSP clock에 적용되므로 볼륨 자동화가 frame rate와 무관하다.
  `ramp`가 true이면 값을 바로 바꾸지 않고 FMOD의 짧은 fade ramp로 잇는다.

## DSP effect

- `AudioBus::AddEffect`는 `LowPass`, `HighPass`, `Compressor`, `Delay`, `Reverb`를 만든다.
- `AudioEffect`는 `SetBypass`와 `SetParameter(AudioEffectParameter, value)`를 제공한다.
  그 효과에 없는 파라미터는 오류로 거절한다. 범위 밖의 값은 가까운 끝 값이 된다.
- 만든 직후의 값과 범위(두 백엔드가 같다. 시험 `--bus-effects`):

  | 효과 | 파라미터 | 처음 값 | 범위 | 소리를 바꾸지 않는 끝 |
  | --- | --- | --- | --- | --- |
  | `LowPass` | `CutoffHz` | 5000 | 10~22000 | 22000 |
  | `HighPass` | `CutoffHz` | 5000 | 10~22000 | 10 |
  | `Reverb` | `WetLevelDb` | −6 | −80~20 | −80 |

- 효과는 bus의 음량·mute·fade 뒤에 있다. bus가 조용해져도 잔향은 남아 울린다.
- bypass한 효과는 소리를 그대로 둔다.
- 효과를 자기 bus보다 먼저 놓는다. bus가 먼저 사라져도 안전하지만, 그 뒤 효과가 계속 들리는지는 백엔드마다 다르다
  (FMOD는 효과가 bus를 붙잡아 계속 들리고, PhantomAudio는 bus와 함께 끝나 그 뒤의 호출이 이유를 돌려준다).
- Reverb send/return은 Reverb를 단 return 버스와 dry 버스의 volume·fade를 조합해 만든다.
- 자동화 파일의 해석과 timeline은 Client 소유다.

## 수명과 mixer 재시작

Clip, Voice, Bus, Effect는 Client 소유 RAII 객체다. mixer sample rate나 DSP buffer를 바꾸기 전에 모두 해제한다
([AudioOutput.md](AudioOutput.md#sample-rate와-dsp-buffer)).

## PhantomAudio 백엔드

`CreatePhantomAudioBackend`와 `CreatePhantomAudioClipBackend`를 `AudioSystem::Initialize`(또는 `EngineConfig`의 두 factory)에 함께 주면
FMOD 대신 PhantomAudio가 백엔드가 된다([AudioOutput](AudioOutput.md#phantomaudio-백엔드)). 기본은 FMOD다.
Client가 쓰는 API(`AudioClip`·`AudioVoice`·`AudioBus`·clock snapshot)는 같다. 다른 점:

| 항목 | PhantomAudio 백엔드 |
| --- | --- |
| output | WASAPI 공유, `NoSound`, `Offline`. `Automatic`은 WASAPI 공유다. `Asio`는 이유와 함께 거절해 `AudioSystem`의 fallback이 다음으로 간다 |
| 장치 | 고르지 않으면 시스템 기본 장치를 따라가고, 고르면 그 장치에서 재생한다. 장치를 잃으면 남은 장치로 다시 열고, 아무것도 열리지 않으면 `NoSound`가 대신한다([출력과 장치](../Dependencies/PhantomAudio/Docs/System.md#출력과-장치)). 장치 없는 output에서는 목록이 비고 `SetOutputDriver`를 거절한다 |
| Clip | `StreamAsyncBuffered`는 [칸 단위로 읽고](#phantomaudio의-칸-단위-읽기), 나머지는 로드 방식과 상관없이 통째로 디코딩해 메모리에 둔다. 디코딩·속도 변환·취소는 FMOD 경로와 같은 worker(`PcmSourceLoad`, `PcmBlockStream`)다 |
| Sample voice의 `Restart` | 새 mixer voice를 시작하고 앞의 꼬리는 계속 울린다(`SampleChannelRing`, 두 자리) |
| Stream voice의 `Restart` | 같은 mixer voice의 위치를 옮긴다. 앞의 위치는 끊긴다. 믹서에서 막 끝난 voice(다음 update 전)의 다시 시작도 소리가 난다 |
| 한 stream clip의 두 번째 `Play` | 새 voice로 함께 울린다. `StreamAsyncBuffered`는 앞의 voice가 끝난다 |
| Clip 해제 | 그 clip의 소리를 멈춘다(64 프레임으로 줄인 뒤) |
| effect | `LowPass`·`HighPass`의 `CutoffHz`와 `Reverb`의 `WetLevelDb`만 있다. `Compressor`·`Delay`와 나머지 파라미터는 이유와 함께 거절한다. 한꺼번에 64개까지다. 소리를 만드는 법은 [Mixer](../Dependencies/PhantomAudio/Docs/Mixer.md#효과)에 있다 |
| output이 바뀔 때 | voice·bus·clock이 이어진다. 바뀌는 동안 흐른 시간만큼 건너뛰고, 일시정지된 voice는 그대로다([stream이 바뀔 때](../Dependencies/PhantomAudio/Docs/Output.md#stream이-바뀔-때)) |
| 장치 시계의 느린 차이 | 장치의 stream에서 clock은 장치가 아니라 시스템 시계의 속도로 간다([장치 시계 맞추기](../Dependencies/PhantomAudio/Docs/Output.md#장치-시계-맞추기)). 그래서 한 블록에 clock이 블록 길이보다 한 프레임 더 가거나 덜 갈 때가 있다. `NoSound`와 `Offline`은 늘 블록 길이만큼 간다 |
| sample rate 변경 | FMOD와 같이 Client의 Clip·Voice·Bus가 살아 있으면 `AudioSystem`이 거절한다. rate가 바뀌면 clock이 0에서 다시 시작한다 |
| buffer 변경 | Client의 Clip·Voice·Bus가 살아 있어도 받는다. output을 다시 열고 voice·bus·clock이 이어진다([AudioOutput](AudioOutput.md#sample-rate와-dsp-buffer)) |
| 한도를 넘는 장치 시계 | 1000 ppm을 넘게 다른 장치에서 소리를 제자리로 맞출지를 `AudioSystem::SetClockCorrection`으로 고른다. 소리를 쥔 채로 언제든 바꾸고, output을 바꿔도 남는다. 기본은 끔이고 `Initialize`마다 끔에서 시작한다. FMOD는 지원하지 않아 켜면 이유를 돌려준다(`SupportsClockCorrection`이 false) |
| 건너뜀과 재개 | clock 없이 재개한 voice는 같은 블록의 건너뜀으로 움직이지 않는다. 시작 clock(`SetDelay`)을 주고 재개하면 clock대로 간다. 차트와 맞아야 하는 재생은 시작 clock을 준다 |
| 한도 | voice는 `maxVirtualChannels`개. 모두 쓰이는 중이면 `Play`·`Restart`가 이유와 함께 실패한다 |
| 백엔드 종료 뒤 | 남은 Clip·Voice·Bus의 호출은 이유를 돌려주고 아무것도 하지 않는다 |

섞는 규칙(ramp 64 프레임, 일시정지, 끝 clock, 건너뜀, 채널, 리샘플)은 PhantomAudio의 [Mixer](../Dependencies/PhantomAudio/Docs/Mixer.md#믹서)에 있다.

### PhantomAudio의 칸 단위 읽기

`StreamAsyncBuffered`의 규칙([위](#streamasyncbuffered): 칸 길이, `Ready`가 되는 때, 칸 밖 이동, 통째로 푸는 경우, 로딩이 멈춘 뒤)은 FMOD
경로와 같다. 다른 것은 칸에서 믹서까지의 길이다.

```text
PcmBlockStream(칸 두 개, lock) → 라이브러리의 채움 스레드(clip마다 하나) → 약 2초짜리 창(lock 없음) → 믹서 스레드
```

- 창과 기다리는 시작의 규칙은 PhantomAudio [System](../Dependencies/PhantomAudio/Docs/System.md)에 있다. 엔진은 `PcmStream`의 두 함수로
  `PcmBlockStream`을 내주기만 한다(`PhantomAudioClip.cpp`의 `BlockFeed`).
- `PcmBlockStream::Arrive`를 부르지 않는다. 라이브러리는 재생하는 자리보다 앞을 미리 읽으므로, 부르면 칸이 읽는 자리를 따라 옮겨 간다.
- 기다리던 voice는 `AudioSystem::Update`에서 시작한다. `PreparationState`는 진행시키지 않고 상태만 알린다.
- 로딩이 멈추면 재생 중이던 voice는 창에 남은 것(최대 2초)까지 들리고 그 뒤 무음이다.
- clip을 놓으면 파일과 칸은 `BackgroundRelease` 스레드에서 해제한다. `ReleaseRetiredClips`가 돌아오면 파일이 닫혀 있다.

## 공통 PCM 시간축

`TryDecodeAudioPcm(path, stop, consume)`는 장치·`AudioSystem` 없이 쓰는 공개 함수다.

- 첫 callback은 빈 span과 함께 채널 수와 원본 sample rate를 준다. 이후 callback은 최대 4096 frame의
  interleaved float PCM을 빌려준다. callback 밖에서 쓸 데이터는 복사한다.
- 이미 취소된 요청은 파일을 열지 않는다. 진행 중 취소는 청크 사이에 확인한다. 취소로 받은 부분 결과는 버린다.
- 열 수 없는 파일(없음, 잠김, 권한 없음)과 디코딩되지 않는 데이터(잘린 머리, 코덱 오류, 바뀌는 형식)는 이유를
  `std::optional<std::string>`으로 돌려준다. 열 수 없는 파일은 callback을 부르지 않는다. 데이터 오류 앞까지 받은 부분은 버린다.
- `consume`이 비어 있으면 계약 위반이다(`FailContract`).
- `OpenSeekablePcm`도 같은 이유를 돌려준다. 읽는 도중 데이터 오류가 나면 reader가 멈추고 `ISeekablePcm::Failure()`가
  이유를 준다. `PcmBlockStream`은 그 이유를 자기 상태로 둔다.
- MP3는 dr_mp3(Info/Xing 프레임과 LAME 지연·끝 패딩을 뺀다), Ogg Vorbis는 stb_vorbis, WAV와 나머지는
  Media Foundation이다. AAC/Opus 전용 디코더는 없고, 나머지 형식의 gapless 처리는 설치된 Windows 코덱을 따른다.
- 파일의 앞부분 무음과 원본 sample rate를 보존한다. 음량 임계값으로 자르거나 형식별 고정 ms를 더하지 않는다.
- Media Foundation은 첫 디코드가 켠 뒤 프로세스 종료까지 켜 둔다(매번 켜고 끄면 스레드 풀 핸들이 남는다).

FMOD clip도 이 PCM을 쓴다.

- FMOD는 압축 파일을 디코딩하지 않는다. Clip이 PCM을 소유하고 raw PCM으로 FMOD에 넘긴다. Stream 계열도 같다.
- 열 수 없거나 디코딩되지 않는 파일, PCM이 없는 파일, backend 길이 한도(`unsigned int` 바이트)를 넘는 PCM은 예외 없이 그 이유로
  Failed가 된다(동기 로드는 `LoadSound`가 이유를 돌려준다). 메모리가 모자라 PCM을 담지 못해도 같다.
- FMOD가 Clip이 만든 PCM 인자를 `FMOD_ERR_INVALID_PARAM`으로 거절하면 계약 위반이다.
- 메모리는 frame 수 × 채널 수 × 4바이트다(`StreamAsyncBuffered`는 칸 두 개). 디스크 캐시는 없다.
- 탐색·재개·재시작은 모두 같은 PCM 좌표를 쓴다.

## 고정 속도와 음정 유지

- `AudioClip::PrepareTimeStretch(rate)`는 비동기 Clip을 로드한 직후, `Poll`이나 `Play` 전에 한 번 부른다.
  그 뒤의 변경은 거절한다. `rate`는 0.5~2.0이고 음정을 유지한다.
- `Poll`은 변환과 native 열기가 끝날 때까지 `Loading`이다.
- 길이와 `startPositionMicroseconds`는 계속 원본 곡의 좌표다. DSP 예약 시각은 그대로다.
- 재생 설정의 `pitch`는 추가 조절이다. 음정을 유지하려면 1로 둔다.
- `TimeStretchPcm`은 같은 변환을 하는 순수 함수다. `TimeStretchedFrames`(round(원본 frame 수 / rate))개의 frame을 돌려주고
  앞부분 무음을 유지한다. 취소되면 빈 `std::optional`이다. 잘못된 인자(1~32채널의 온전한 frame이 아님, rate가 0.5~2.0 밖)는
  계약 위반이다. Clip은 변환 전에 출력이 backend 길이 한도를 넘는지 보고 넘으면 그 이유로 Failed가 된다.
- Signalsmith Stretch를 쓴다(`Engine/Audio/ThirdParty/Signalsmith/UPSTREAM.md`).

## 검증

`PhantomCore.Collision.Tests`의 기본 실행(`TestManagedPlayback`, `TestAudioMixerClockEstimator`)과 `--audio-clock`,
`--audio-pcm`, `--pcm-blocks`, `--block-playback`, `--mixer-backend`, `--mixer-streams`, `--bus-effects`([Testing.md](Testing.md)). 실제 장치 청취는 자동 검사가 아니다.

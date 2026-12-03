# 예약 재생, 버스와 실시간 오디오 효과

이 문서는 출력 API와 장치 열거를 다루는 [AudioOutput.md](AudioOutput.md)에 이어,
게임 플레이 중 사용하는 backend-neutral 재생 계층을 설명한다. FMOD 타입은
`Engine/Audio/Backend/Fmod` 밖으로 노출되지 않는다.

## 비동기 위치 준비

Play/Restart의 성공은 요청 수락이며 비동기 탐색 완료를 의미하지 않습니다.
`AudioVoice::PreparationState()`는 Loading/Ready 또는 실패한 이유(문자열)를 값 하나로 반환하며,
스트림 생성 내부 탐색 → 요청 위치 탐색 → 완료를 겹치지 않게 진행합니다.
호출자는 paused Voice를 유지하고 매 Update에서 확인한 뒤, Ready일 때 새 clock snapshot으로
예약하고 unpause합니다. 탐색 중 새 요청은 이전 native 탐색 완료 후 최신 목표로 이동합니다.
SetPaused(false)도 준비 중에는 실제 unpause를 완료 시점까지 미룹니다.
AudioPlaybackManager::Update도 준비를 진행합니다. 직접 생성한 Voice는 준비 완료까지
보관하고 직접 polling해야 하며, 준비 중 wrapper를 버리는 fire-and-forget은 지원하지 않습니다.

일시정지는 살아 있는 음악 Voice를 유지하고 목표 위치로 Restart할 수 있습니다.
Manager::Restart는 종료/탈취된 채널만 같은 ID 아래 새 Voice로 교체하고, 살아 있는 채널의
실제 오류는 보존합니다. 파일 끝 미만의 us가 반올림으로 끝 프레임이 되는 경우 마지막
유효 프레임으로 제한하며 파일 끝 이상의 요청은 계속 거부합니다.
FindVoice의 빌린 포인터는 종료 채널을 교체한 Restart에서도 무효가 되므로 호출 후 다시 조회합니다.

SDK 회귀는 종료 중 Restart 교체와 활성 채널 실패 보존을, 공개 SDK NoSound 검사는 같은
MP3의 반복 재사용, 같은 채널의 0/1/5초 탐색, 종료 샘플 교체, 끝 1us 전 허용/끝 거부와
지연 Clip 정리 후 종료를 검사합니다. 실제 출력 장치 청취는 자동 검사 범위가 아닙니다.

## 하나의 DSP 기준 타임라인

`AudioSystem::CaptureClockSnapshot()`은 같은 QPC tick의 DSP clock,
software mixer sample rate, QPC tick과 QPC frequency를 반환한다. Client는 이 값으로
게임의 단일 리듬 타임라인을 DSP clock에 고정하고 음악, BMS 사운드와 히트사운드를
모두 같은 clock domain에 예약한다. 렌더 프레임이나 Update 횟수는 오디오 예약 시각의
기준으로 사용하지 않는다.

software mixer는 장치 주기마다 깨어나 block 단위로 섞으므로 FMOD의 날 DSP clock은
그 주기(WASAPI 공유 모드에서 약 10 ms)의 계단으로 움직인다. 날값을 QPC와 바로
짝지으면 기준점마다 그 폭만큼 무작위 오차가 생긴다. 그래서 스냅샷의 `dspClock`은
계단을 없앤 추정값이다.

- FMOD backend는 master group의 통과 DSP로 섞인 block마다 QPC와 block 뒤 clock을
  기록한다. mixer thread는 대기 없이 고정 링에 쓰고, 읽는 쪽은 seqlock 순서로 검증한다.
- 깨어날 때마다 mixer는 장치보다 일정 목표만큼 앞설 때까지 섞으므로, 깨어난 직후
  clock이 공칭 rate 직선보다 앞선 양은 목표 + 1 block 미만이다. 늦게 기록된 깨어남은
  이 값을 줄이기만 하므로, 최근 2초의 최대 앞섬 − 1 block이 목표의 안정된 추정이다.
- 이 직선을 반 block과 깨어남 사이의 평균 톱니 낙차만큼 내려, 임의 시각에 읽은
  날값의 평균과 맞춘다. 깨어남 위상이 block 격자를 고르게 지나는 WASAPI에서는
  예전 평균이 유지되고, 위상이 block 경계에 고정된 mixer에서는 반 block 안에서 다르다.
- 결과는 한 mixer 안에서 줄어들지 않는다. 날값보다 최대 반 주기쯤 앞설 수 있으므로
  `SetDelay`/`startDspClock` 예약은 최소 한 mixer 주기 뒤로 잡는다.
- 기록이 0.2초(또는 깨어남 8번) 미만이거나, 마지막 block 뒤 0.1초(또는 깨어남 간격
  4배)가 지났거나, 추정이 날값과 크게 어긋나면 날값을 반환한다. `smoothed`가 이를 알린다.
- output·driver 변경과 mixer 재시작은 기록을 새로 시작한다. 날값은 `AudioSystem::DspClock()`으로
  계속 읽을 수 있다. 다른 backend는 `IAudioBackend::EstimateDspClock`을 재정의하지 않으면
  날값을 쓰고, 같은 계산이 필요하면 공개 `AudioMixerClockEstimator`를 쓸 수 있다.

```cpp
const PhantomCore::AudioClockSnapshot clock =
    audio.CaptureClockSnapshot();

PhantomCore::AudioPlaybackSettings playback;
playback.startDspClock = scheduledDspClock;
playback.volume = 0.85F;

std::unique_ptr<PhantomCore::AudioVoice> voice =
    clip->Play(playback, hitSoundBus.get(), error);
```

`startDspClock`이 비어 있으면 즉시 재생하고, `endDspClock`이 비어 있으면 원본 끝까지 재생한다.
`AudioPlaybackManager::Play`는 재생 ID를 `std::optional`로 돌려주며 시작하지 못하면 비어 있다.
`AudioVoice`는 pause, stop, volume과 pitch를
제어한다. `Restart()`는 기존 native Voice/Channel의 재생 위치를 지정한 시작 위치(기본 0)로 되돌리고
새 설정과 Bus를 적용하므로, 같은 짧은 효과음을 겹치지 않고 다시 시작할 때 별도
Channel을 만들지 않는다. Voice 객체를 버려도 재생은 계속되며 명시적으로
`Stop()`한 경우에만 정지한다. Voice는 Clip의 native sound를 빌리므로 Clip은 그 Voice가 파괴될
때까지 살아 있어야 한다. `AudioPlaybackManager`는 Voice마다 Clip을 함께 붙잡아 이 계약을 지킨다. 긴 음악은 `AudioLoadMode::Stream`, 짧은 히트사운드는
`AudioLoadMode::Sample`로 로드한다.

## SceneGameClient 공통 재생 관리

`SampleAsync`는 Sample의 CREATESAMPLE에 NONBLOCKING을 적용합니다. StreamAsync처럼
Poll이 Ready를 알린 뒤 재생해야 하며 기존 동기 Sample/Stream 값은 유지합니다.
SceneGameClient는 native Voice 종료 확인을 최대 500Hz(2ms 주기)로 실행합니다.
AudioPlaybackManager를 직접 사용하는 호출자의 Update는 즉시 검사하며, 입력 timestamp나
DSP 예약 정밀도에는 영향이 없습니다.

원본 위치 탐색·길이·퇴역 계약은 `PhantomCore.Collision.Tests`의 SDK 검사가 원본 us
위치·길이·DSP 예약 전달과 Loading Clip 유지/Ready 후 해제로 검사한다.
Client의 에디터 회귀는 실제 MP3의 정확한 비동기 열기/끝부분 seek/정상 종료/범위 밖
위치 거부를 FMOD NoSound로 검사한다. 물리 장치 청취나 수동 UI 검증은 아니다.

`AudioLoadMode::StreamAsync`는 FMOD 비동기 파일 열기를 사용한다. 생성 직후의 clip은
재생 준비가 끝나지 않았을 수 있으므로 `AudioClip::Poll()`을 polling한다(Loading/Ready/Playing 또는 실패한 이유. 아래에서 Failed는 이유를 받은 상태). Poll만 로딩을 진행하고,
const인 `GetDurationMicroseconds`는 마지막 Poll이 도달한 상태를 읽기만 한다.
`Ready`에서 재생하고 `Failed`의 오류를 처리한다. `Loading`은 열기/버퍼 작업 중,
`Playing`은 mixer가 사용 중인 상태다. 기존 Sample/Stream의 동기 로드는 유지한다.
Clip을 Loading/Playing에서 해제하면 native I/O 또는 mixer를 기다릴 수 있으므로
UI caller는 준비가 끝날 때까지 소유권을 유지하고, 정지한 clip도 Ready/Failed를 확인한 뒤
해제한다. 최종 시스템 종료에서는 RetireClip의 Sound를 먼저 release하여 native I/O가
끝나게 한 뒤 FMOD를 close합니다. 종료 도중에만 이 release가 기다릴 수 있으며,
런타임 Update/Scene 전환의 retire는 계속 비차단 polling을 사용합니다. 이 동작은
[FMOD Sound::getOpenState/release](https://www.fmod.com/docs/2.03/api/core-api-sound.html)에 따른다.

`StreamAsyncAccurate`는 비동기 열기에 `FMOD_ACCURATETIME`을 더한다. VBR 파일의
전체 길이/PCM seek 테이블 준비도 비동기 작업에 포함되므로 Ready까지 기다린다.
`AudioClip::GetDurationMicroseconds`는 원본 PCM frame 수와 기본 주파수로 길이를 계산하고,
준비 전이나 실패하면 비어 있는 `std::optional`과 이유를 돌려준다.
`AudioPlaybackSettings::startPositionMicroseconds`는 출력 DSP clock과 독립적인 파일 위치이며
가장 가까운 원본 PCM frame으로 변환한다. 파일 끝 이상은 오류다.
원본 sample rate와 정확한 VBR seek 요건은 [FMOD Sound API](https://www.fmod.com/docs/2.03/api/core-api-sound.html)를 따른다.
비동기 stream seek도 Loading 상태를 거칠 수 있다. paused Voice로 준비하고 Poll이
Ready/Playing이 된 후 `AudioVoice::SetDelay(startDspClock, endDspClock, error)`와 SetPaused(false)로
실제 시작을 예약한다. 기본 시작 위치 0인 새 Voice는 불필요한 seek를 수행하지 않는다.

`StreamAsyncBuffered`는 긴 음원을 통째로 풀지 않고 6분짜리 칸 두 개(`PcmBlockStream`)로 나눠 풉니다(사용자 결정 2026-12-03).

- 음원을 열 때 첫 칸(6분, 짧은 음원은 전체)을 쉬지 않고 모두 풀고 나서 Ready가 됩니다. Ready가 되자마자 다음 칸을 풀기 시작합니다.
- 한 칸을 재생하는 동안 배경 스레드가 다음 칸을 1분에 걸쳐 고르게 채웁니다. 재생보다 6배 빠릅니다.
- 칸 밖으로 이동하면 그 자리의 2초를 쉬지 않고 풀면 준비되고, 나머지는 같은 속도로 고르게 채웁니다. 새로 연 칸은 그 자리의 10초 앞부터 담아 짧은 되감기가 바로 됩니다.
- 칸 밖으로 이동하면 그 자리까지 다시 풉니다. MP3는 풀면서 30초마다 해독기 상태를 기억해 그 지점부터, OGG는 처음부터 풉니다.
  dr_mp3와 stb_vorbis의 seek는 통째로 푼 것과 샘플이 어긋나므로 쓰지 않습니다.
- 재생하는 샘플은 통째로 푼 것과 같습니다. 길이는 파일에 적힌 값이라 실제보다 조금 길 수 있고 그 부분은 무음입니다.
- MP3·OGG가 아닌 음원, 길이가 적혀 있지 않은 음원과 고정 속도 변환(`PrepareTimeStretch`, 1배가 아닐 때)은 통째로 풉니다.
- 칸 길이는 `AudioConfig::streamBlockSeconds`입니다(시험용으로만 줄임). 재생 중 샘플이 모자라 무음이 나간 횟수는 Clip을 놓을 때
  `AudioSystem::TakeRecords`로 알립니다.
- 이동을 요청하면 Voice는 멈춘 채로 있고 그 자리가 준비될 때까지 `PreparationState`가 Loading입니다.

Clip이 쥔 큰 PCM과 칸은 backend가 소유한 `BackgroundRelease` 스레드에서 해제합니다. 수백 MB를 돌려주는 데 수십 ms가 걸려
주 스레드에서 하면 화면 전환이 멈칫하기 때문입니다. native sound는 그 전에 주 스레드에서 release합니다.

UI 소유자가 취소/정지한 Clip은 `AudioSystem::RetireClip(shared_ptr)`로 소유권을 넘길 수 있다.
AudioSystem::Update는 Clip을 Poll하여 Ready/Failed가 된 Clip을 해제하며 Loading/Playing은 유지한다.

더 필요 없는 비동기 Clip은 유지·retire하기 전에 `AudioClip::CancelLoading()`을 부른다.
worker 단계(디코딩, 이어서 고정 속도 변환)의 정지를 요청하며, worker는 PCM 블록 사이에서 멈춘다.
취소된 Clip은 Ready가 되지 않는다. worker가 멈출 때까지 Poll은 Loading이고 그 뒤 Failed이므로
polling이나 RetireClip이 곡 전체 디코딩을 기다리지 않고 해제한다. 취소된 Clip은 native sound를 열지 않으므로
Voice를 만들지 않는다. worker가 이미 끝났어도 Poll이 결과를 게시하기 전이면 그 PCM을 버리고 Failed로 끝낸다.
native sound를 연 뒤(Poll이 한 번 결과를 게시한 뒤)와 Failed인 Clip은 취소할 것이 없어 false를 돌려주고 그대로다.
같은 파일을 다시 요청하면 새 Clip이 자기 worker로 처음부터 디코딩한다. 취소는 반복해 불러도 true를 돌려준다.
취소는 예상된 결과이므로 예외를 쓰지 않는다. 멈춘 worker는 PCM 없이 돌아오고, Poll은 그것을 Failed와
"PCM source loading was cancelled."로 알린다. worker·Client thread 어디서도 C++ 예외가 던져지지 않는다.
디코딩 자체가 실패한 경우(깨진 파일 등)만 예외로 알려 Failed가 된다.
Clip을 그냥 해제해도 소멸자가 정지를 요청하지만 worker가 멈출 때까지 기다리므로, Client thread에서는
CancelLoading 뒤 polling·retire로 놓는다.

`AudioSystem::DiscardClip(shared_ptr)`은 이 두 단계를 한 번에 한다(곡 전환, 플레이·에디터 소스 정리, 미리듣기에서 같이 씀).
넘겨받은 것이 마지막 소유자이면 CancelLoading으로 디코딩을 멈추고, Voice나 다른 소유자가 아직 들고 있으면 로딩을 그대로 둔다.
그다음 RetireClip처럼 retire 목록에 넣는다. 예외를 던지지 않는다.
Voice를 먼저 정지해야 하며 API/Update는 같은 Client thread에서 호출한다.
시스템 종료에서는 backend 작업을 먼저 종료하고 남은 retire 목록을 해제한다.
이는 다른 Clip/Voice의 소유권이나 SceneGameClient 공통 재생을 바꾸지 않는다.


`SceneGameClient::AudioPlayback()`은 Client 전체 수명의 `AudioPlaybackManager`를
제공한다. Scene factory에는 `std::ref(AudioPlayback())`로 같은 관리자를 전달할 수
있다. Scene 전환은 이 관리자의 재생을 자동으로 중단하지 않는다.

```cpp
// A SceneGameClient hook: registration/loading remains Client policy.
std::string error;
std::shared_ptr<PhantomCore::AudioClip> clip = services.audio.LoadSound(
    path, PhantomCore::AudioLoadMode::Stream, error);
const auto id = AudioPlayback().Play(clip, {}, nullptr, error);
if (auto* voice = AudioPlayback().FindVoice(id))
{
    static_cast<void>(voice->SetPaused(true, error));
}
static_cast<void>(AudioPlayback().Stop(id, error));
```

- `Play`는 Voice와 재생에 필요한 Clip/선택적 Bus를 보관하고 재사용되지 않는 ID를
  반환한다. 실패 시 ID는 0이며 오류 문자열을 제공한다.
- `FindVoice`의 포인터는 빌린 참조다. `Stop`, `StopAll`, 이후 `Update`가 자원을
  정리할 수 있으므로 오래 저장하지 말고 ID로 다시 조회한다.
- `Restart`는 기존 ID와 native Voice/Channel을 유지하면서 처음부터 재생하고,
  성공한 경우 새 Bus를 관리자가 대신 보관한다. 이미 끝나 native handle이 만료된
  Voice는 새 `Play`로 시작해야 한다.
- `SceneGameClient::Update`는 Scene과 Client hook 갱신 후 끝난 재생을 정리한다.
  일시정지 중이거나 DSP 시각에 예약된 Voice도 재생이 유효한 동안 유지한다.
- `Stop`은 native stop을 명시적으로 호출한다. 실패하면 해당 재생은 계속 관리한다.
  `StopAll`은 종료용 best-effort 정지 후 자원을 해제한다. Client 종료와 초기화 실패
  시 Scene 정리를 마친 뒤 `StopAll`을 호출하며 그 다음 엔진이 AudioSystem을 종료한다.
- 관리자는 Client 스레드에서 사용한다. Bus의 부모와 별도로 생성한 DSP Effect는
  호출자가 필요한 기간 동안 유지해야 한다.

파일 경로/SoundId 목록, 음악·효과음 bus 이름, 리듬 시간의 DSP 변환은 Client 정책이다.
관리자는 파일을 자동 검색하거나 모든 음악을 캐시하지 않는다. Scene이 재생 종료를
원하면 자신의 ID만 `Stop`한다. 다른 Scene까지 이어질 BGM은 전역 관리자가 유지한다.

## Mixer bus

`AudioSystem::CreateBus`는 Client 소유 `AudioBus`를 만든다. Parent를 생략하면
Master 아래에 연결되고 parent를 지정하면 계층적 버스 그래프를 구성한다.

```text
Master
├─ Music
├─ HitSound
├─ TickSound
└─ UserInputFeedback
```

버스는 volume, pitch, mute와 DSP clock fade point를 제공한다. `AddFadePoint`의
`ramp`가 true이면 FMOD의 fade ramp를 사용하므로 YME 볼륨 자동화를 frame rate와
독립적으로 재생할 수 있다.

## DSP effect

`AudioBus::AddEffect`는 LowPass, HighPass, Compressor, Delay, Reverb를 지원한다.
효과 객체는 `AudioEffectParameter`의 공통 파라미터만 노출하고 FMOD enum이나 DSP
pointer는 공개하지 않는다. 적용할 수 없는 파라미터는 명시적인 오류로 거절된다.

Reverb send/return은 별도의 Reverb return 버스와 dry 버스의 volume/fade 자동화를
조합해서 구성한다. 게임별 YME parser와 automation timeline은 Client 영역이며,
엔진은 그 결과를 sample clock에 적용하는 범용 기능만 담당한다.

## 수명과 mixer 재시작

Clip, Voice, Bus, Effect는 모두 Client 소유 RAII 객체다. Mixer sample rate나 DSP
buffer를 재시작하기 전에는 이 객체를 모두 해제해야 한다. 이 규칙은 재초기화로 인해
FMOD native handle이 조용히 무효화되는 상황을 막는다.

## 공통 PCM 시간축

`Audio/Decode/AudioPcmDecoder.h`의 `DecodeAudioPcm(path, stop, consume)`는
장치/AudioSystem 없이 실행하는 공개 SDK 함수입니다. 첫 빈 callback은 채널 수와
원본 sample rate를 제공하고 이후 callback은 최대 4096프레임의 interleaved float
PCM을 빌려줍니다. callback 밖에서 사용할 데이터는 호출자가 복사합니다.
이미 취소된 요청은 파일을 열지 않으며 진행 중 취소는 다음 청크 전에 확인합니다.
취소로 받은 부분 결과를 완성된 음원으로 게시하면 안 됩니다.
열 수 없는 파일(없음, 잠김, 권한 없음)은 예상할 수 있는 실패라서 `TryDecodeAudioPcm`은 그 이유를
`std::optional<std::string>`으로 돌려주고 callback을 부르지 않습니다. `DecodeAudioPcm`은 같은 이유를
`std::runtime_error`로 던집니다. 데이터가 깨진 파일은 둘 다 예외로 알립니다.
FMOD backend의 PCM 클립도 `TryDecodeAudioPcm`을 쓰므로, 열 수 없는 파일은 worker가 예외 없이 그 이유를 돌려주고
클립은 같은 문구로 `Failed`가 됩니다(동기 로드는 `LoadSound`가 그 문구와 함께 빈 클립을 돌려줌).

MP3는 고정한 dr_mp3의 고수준 API로 Info/Xing 프레임과 LAME 지연/끝 패딩을
제외합니다. Vorbis는 기존 stb_vorbis, WAV와 나머지 Windows 코덱은 Media Foundation
경로를 공통 사용합니다. 새 AAC/Opus 전용 디코더는 추가하지 않았습니다.
파일의 의도된 앞부분 무음과 원본 sample rate는 보존하며, 음량 임계값으로 자르거나
형식별 고정 ms를 더하지 않습니다. AAC 등 기존 Windows 코덱의 메타데이터 처리는
설치된 디코더에 따르며 모든 파일의 gapless 정보를 추정 복원한다고 보장하지 않습니다.

Media Foundation은 첫 디코드가 켠 뒤 프로세스가 끝날 때까지 켜 둡니다.

- 정적 객체가 `MFStartup` 참조 하나를 들고, 프로세스 종료(정적 소멸) 때 다중 스레드 아파트 안에서 `MFShutdown`으로 돌려줍니다.
- 디코드마다 완전히 켜고 끄면 작업 큐의 스레드 풀 핸들이 매번 남기 때문입니다.
- 각 디코드도 자기 참조를 따로 잡으므로, 종료 중에 아직 돌던 디코드가 끊기지 않습니다.

FMOD clip factory는 압축 파일을 다시 디코딩하지 않습니다. 공통 PCM을 소유하고
FMOD OPENRAW/OPENMEMORY로 전달합니다. Stream 계열도 PCM은 메모리에 먼저
준비되며 raw-memory 스트림과 PCM 소유권은 clip이 유지합니다. Async 계열은 worker에서
디코딩한 뒤 Client 스레드의 Poll에서 native sound 생성을 시작합니다. 기존
Loading/Ready/Failed, Voice 준비, DSP 예약과 RetireClip 계약은 유지합니다.
긴 음악의 메모리는 float PCM의 프레임 수 × 채널 수 × 4바이트이며 디스크 캐시는 없습니다.
샘플 수/byte 길이 범위를 검사하고 초기 탐색/재개/재시작 모두 동일한 PCM 좌표를 사용합니다.

`PhantomCore.Collision.Tests --audio-pcm [UTF-8 audio path]`는 실제 SDK API로 LAME 패딩,
원본 앞 무음, 취소, 재생 길이 일치, 비동기 로딩과 반복 탐색을 검증합니다.

## 고정 속도와 음정 유지

`AudioClip::PrepareTimeStretch(rate, error)`는 비동기 clip을 로드한 직후,
Poll이나 Play 전에 한 번 설정합니다. 0.5..2.0의 고정 속도로
원본 PCM을 worker에서 변환하며, Poll은 변환과 native 열기가 끝날 때까지
Loading입니다. 완료 후 변경 요청은 거절합니다. 공개 duration과 Play/Restart의
startPositionMicroseconds는 계속 원본 곡의 좌표입니다. 변환된 PCM의 좌표로
변환하는 것은 backend의 책임이고 DSP 예약 시각은 그대로 전달합니다.
재생 설정의 pitch는 추가적인 음정/속도 조절이므로, 음정을 유지하려면 1을 사용합니다.

순수 PCM 함수 `TimeStretchPcm`도 같은 SDK에 제공됩니다. interleaved float PCM을
받고 round(sourceFrames / rate)개의 프레임을 반환합니다. Signalsmith Stretch와
Linear의 고정 MIT 소스를 사용하며, 입력 lookahead와 출력 latency를 보정합니다.
의도된 앞부분 무음은 유지하며 에너지 임계값으로 정렬하지 않습니다. 취소는
청크 사이에 확인하고 부분 결과 대신 빈 `std::optional`을 반환합니다(예외 없음). 큰 변경 비율의 음질은
원본에 따라 달라질 수 있습니다. 버전과 라이선스는
Engine/Audio/ThirdParty/Signalsmith/UPSTREAM.md에 기록합니다.

SDK `--audio-pcm` 검증은 0.5/1/1.5/2배속의 정확한 길이·440Hz 음정·스테레오
일관성·transient 정렬·취소, 비동기 clip의 원본 길이와 원본 좌표 탐색을 검사합니다.
취소 검사는 `ThrownExceptionWatch`로 디코딩·변환 취소, 완료와 겹친 취소, 로딩 중 해제, retire 해제 동안
던져진 C++ 예외가 0개인지도 확인합니다.

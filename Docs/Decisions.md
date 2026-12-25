# 엔진 설계 결정

엔진이 소유하는 확정된 결정을 ID(`ENG-03`)와 하위 ID(`ENG-03.1`)로 적는다. 각 항목은 **무엇을 정했는지**와 필요한 이유만 담고,
상세 계약은 각 기능 문서가 소유한다. Client 저장소의 설계 결정(`Docs/Design/Decisions.md`, 카테고리 9)과 같은 형식이다.

- ID와 하위 ID는 문서나 코드를 옮겨도 바꾸지 않는다. 지운 하위 ID의 번호는 다시 쓰지 않는다.
- 기능 문서와 코드는 사용자 결정을 다시 풀어 쓰지 않고 하위 ID로 인용한다(예: `ENG-03.1`).
- 하위 ID는 사용자 결정이다. `(구현 선택)`이 붙은 것만 구현 선택이다(사용자가 따로 정하지 않은 이름·구조·수치·절차).
- 바뀌기 전의 동작과 경위는 적지 않는다. Git 이력과 PR 설명에서 본다.
- 엔진과 Client가 함께 쓰는 결정은 Client 저장소가 소유한다. 여기에 다시 적지 않는다:
  빌린 포인터 검사(Client `ARC-02`), 계약 위반(`ERR-01`), 히트사운드 채널(`AUDIO-01`), 소유권·전역 상태 금지 같은 코드 원칙(Client `Docs/Design/Principles.md`).

| ID | 결정 |
| --- | --- |
| [ENG-01](#eng-01-경계와-공개-면) | 경계와 공개 면 |
| [ENG-02](#eng-02-소유와-수명) | 소유와 수명 |
| [ENG-03](#eng-03-갱신-방식) | 갱신 방식 |
| [ENG-04](#eng-04-시간입력렌더) | 시간·입력·렌더 |
| [ENG-05](#eng-05-오류와-진단) | 오류와 진단 |
| [ENG-06](#eng-06-visual2d와-오디오) | Visual2D와 오디오 |
| [ENG-07](#eng-07-검증) | 검증 |

## ENG-01 경계와 공개 면

- **ENG-01.1** 재사용 가능한 엔진 코드만 둔다. 게임 규칙, Scene ID, 게임 자산, 화면 전환 정책은 Client 저장소에 둔다.
  기준은 "다른 게임에서도 같은 뜻으로 재사용되는가"다.
- **ENG-01.2** Client에 주는 것은 `Engine/SDK/PhantomCore.vcxproj`(정적 라이브러리 `PhantomCore.lib`) 하나와 공개 헤더 `PhantomCore.h` 하나다.
- **ENG-01.3** 공개 API에 FMOD·D3D12 구현 전용 타입을 노출하지 않는다. FMOD는 backend-neutral 오디오 API 뒤에 둔다.
- **ENG-01.4** 생성 헤더 `PhantomCore.h`는 커밋한다. 생성 파일 표시(`.gitattributes`)와 CI의 생성 결과 일치 검사를 둔다.
- **ENG-01.5** (구현 선택) FMOD SDK 파일·import library·런타임 DLL을 커밋하지 않는다.
- **ENG-01.6** (구현 선택) 공개 헤더 목록과 선언 순서는 `Engine/SDK/PublicHeaders.props` 한 곳에 적는다.

상세: [EngineOverview](EngineOverview.md#1-가장-먼저-알아야-할-것), [EngineIntegration](EngineIntegration.md).

## ENG-02 소유와 수명

- **ENG-02.1** API가 소유를 명시하지 않은 raw pointer는 비소유 참조다.
- **ENG-02.2** `SceneManager`가 Scene 팩토리와 수명 정책을 소유한다. Scene은 `RegisterScene`으로 등록하고 지연된 `ChangeScene`으로 전환하며,
  Scene이 자기 자신을 지우지 않는다. Scene ID와 어느 Scene으로 갈지의 정책은 Client가 소유한다.
- **ENG-02.3** (구현 선택) `EngineServices`의 참조는 Client `Initialize`부터 `Shutdown` 시작까지 유효하다(실패 경로 포함). Run은 서비스를 Client보다 오래 둔다.

상세: [EngineOverview](EngineOverview.md#4-실행과-객체-수명), [BorrowedPointers](BorrowedPointers.md).

## ENG-03 갱신 방식

- **ENG-03.1** 바뀐 것에서 파생되는 값은 setter에서 다시 계산하지 않고 "낡음"으로만 표시하며, `const` get이 읽을 때 한 번 계산한다(게으른 갱신).
  정리·최적화·리팩터링으로 즉시 갱신으로 바꾸지 않는다. 바꾸려면 사용자 결정이 먼저다.
- **ENG-03.2** `mutable`은 dirty 플래그와 `const` get 갱신(lazy)과 감시 카운터(counter)에만 쓴다. 그 밖의 `mutable`은 두지 않는다.
- **ENG-03.3** (구현 선택) 공용 부품은 `LazyValue`다. `style-allow(mutable)`에 `lazy,`나 `counter,`로 시작하는 이유를 적는다.
  읽는 쪽은 한 스레드이고, 시험 `TestLazyWorkIsDoneOnRead`가 계산이 읽을 때 한 번만 일어남을 센다.

상세: [EngineOverview](EngineOverview.md#게으른-갱신확정-설계).

## ENG-04 시간·입력·렌더

- **ENG-04.1** `Update`는 `Sleep`·VSync 대기 없이 가능한 한 자주 부르고, `Render`는 렌더 마감에만 부른다. 렌더 마감(`RenderSchedule`)은
  창이 있는 모니터 주사율의 1배·2배·무제한이다.
- **ENG-04.2** 입력은 Win32 Raw Input의 Virtual-Key 값을 그대로 쓰고 엔진 키 enum을 두지 않는다. 마우스 절대 위치는 UI 배치용이고,
  리듬 판정은 순서가 보장된 Raw Input QPC 이벤트를 쓴다(Client `TIME-01`).
- **ENG-04.3** 창이 다른 프로그램 뒤에 있을 때는 `Render`만 상한(기본 30 Hz) 이하로 줄인다. `Update`·입력 시각·오디오는 그대로다.
- **ENG-04.4** (구현 선택) 오디오 갱신은 렌더와 따로 별도 마감(기본 500 Hz)을 쓰고 렌더를 제한하지 않는다.
- **ENG-04.5** (구현 선택) 모니터 주사율은 `QueryDisplayConfig`의 분수 값을 쓴다. 얻지 못하면 명목 값이다.

상세: [EngineOverview](EngineOverview.md#5-시간입력렌더-스케줄), [WindowControl](WindowControl.md).

## ENG-05 오류와 진단

- **ENG-05.1** crash와 장치 손실 때 덤프와 진단 보고(`CrashDumpService`, 장치 끊김 보고서, DRED)를 남기는 장치를 유지한다.

상세: [EngineDiagnostics](EngineDiagnostics.md). 계약 위반은 Client `ERR-01`이다.

## ENG-06 Visual2D와 오디오

- **ENG-06.1** Visual2D의 노드·컴포넌트·입력 라우팅·9개 앵커·surface UV 매핑은 backend-neutral이다. D3D12 그리기는 `Engine/Graphics.D3D12/Visual2D`에 둔다.
- **ENG-06.2** (구현 선택) 월드 표시는 `Visual2DCanvas`를 조합하고 상속하지 않는다.
- **ENG-06.3** 자체 믹서(`AudioMixer`)와 출력(`IAudioOutput`)을 FMOD와 나란히 둔다. 기본 백엔드는 FMOD다. 기본을 바꾸거나 FMOD를 빼는 것은 사용자 결정이 먼저다.
- **ENG-06.4** 믹서의 시계는 장치 시각이다. 장치가 낼 소리 없이 지나간 프레임(`AudioOutputBlock::skippedFrames`)은 출력이 알리고,
  믹서는 그만큼 건너뛴다. 밀린 소리를 늦게 이어 붙이지 않는다.
  출력은 자기 stream의 블록 사이만 센다. stream이 바뀌는 사이(닫고 다시 열기, 잃은 장치)는 timeline을 가진 믹서 백엔드가
  블록의 QPC 시각과 지연으로 센다(`AudioStreamHandover`). 새 stream은 앞 stream의 마지막 블록을 모르기 때문이다.
  지키는 것은 하나다: clock 값 C의 소리가 들리는 시스템 시각은 stream이 바뀌어도, 재생 중에 장치가 지연을 바꿔도 같다.
  늦으면 건너뛰고, 이르면(앞 stream이 버퍼에 섞어 두고 내지 못한 만큼, 장치의 지연이 줄어든 만큼) 무음을 내며 clock을 멈춘다.
  출력이 아니라 백엔드가 맞춘다: 모든 출력에 한 곳에서 적용되고, clock이 멈춘 것을 clock 추정이 알아야 하기 때문이다.
  장치 시계와 시스템 시계의 느린 차이는 맞추지 않고 따라간다(곡 중간에 여러 번 끊지 않는다). Client는 재생을 시작·재개할 때만 두 시계를 잇고
  그 뒤는 시스템 시계로 가므로, clock이 앞서 가면 그만큼 소리가 일찍 들린 채 남는다.
- **ENG-06.5** 믹서의 sample rate는 출력이 연 stream의 것이다. rate가 다른 음원은 voice마다 리샘플한다.
  voice가 살아 있는 동안 출력을 다시 열면 믹서의 rate를 요청하고, 장치의 rate가 다르면 출력이 변환한다. 재생 중에 장치가 바뀌어도
  voice와 시계, 그 시계로 예약한 것이 이어져야 하기 때문이다. voice가 없을 때 다시 열면 Client가 요청한 rate(없으면 장치의 rate)를 따르고,
  rate가 바뀌면 믹서가 처음부터 시작한다(시계 0).
- **ENG-06.6** 믹서 스레드(`IAudioOutputSource::Render`)는 lock·할당·대기를 하지 않는다. Client 스레드의 변경은 고정 크기 큐로 보내고
  다음 블록의 시작에 적용한다. 믹서가 쓸 메모리는 만들 때 모두 잡는다.
- **ENG-06.7** (구현 선택) 믹서는 늘 stereo float로 섞는다. 장치의 채널 배치와 샘플 형식은 출력이 맞춘다.
- **ENG-06.8** (구현 선택) voice가 모두 쓰이는 중이거나 명령 큐가 가득이면 새 요청을 이유와 함께 거절한다. 울리던 소리를 끊어 자리를 만들지 않는다.
  정지와 bus 파괴는 거절하지 않고 자리가 날 때 보낸다.
- **ENG-06.9** 출력이 블록마다 알린 지연(`AudioOutputBlock::latencyFrames`)을 clock snapshot(`outputLatencyFrames`)에 싣는다.
  지연을 알 수 없는 백엔드(FMOD)와 `Offline`은 0이다. `NoSound`는 자기 버퍼에 쌓인 길이다.
- **ENG-06.10** 받아들인 시작은 반드시 소리가 난다. 다시 시작(`RestartVoice`)은 voice에 새 id를 준다: 믹서 스레드가 그 voice를 방금
  스스로 끝냈고 Client가 아직 모르는 때에도 새 소리가 그 slot에서 시작하고, 뒤늦게 보이는 옛 끝은 새 소리의 끝으로 읽히지 않는다.
  voice의 끝은 큐가 아니라 slot마다 한 칸(끝난 generation)에 적는다. 한 slot이 `Collect` 사이에 여러 번 끝나도 넘치지 않는다.
- **ENG-06.11** 건너뛴 프레임은 그 블록 전부터 울리던 voice만 옮긴다. clock을 준 변경은 clock대로 간다(시작 clock이 건너뛴 사이면 지난 만큼
  들어간 위치). clock 없는 시작과 재개는 건너뛴 뒤에 시작하고, 일시정지된 voice는 움직이지 않는다. 명령을 먼저 적용하고 건너뛰는 순서는
  clock을 준 변경이 건너뜀과 같은 블록에 와도 clock과 맞게 하려는 것이다. 차트처럼 시계와 맞아야 하는 쪽은 시작 clock을 준다.
- **ENG-06.12** 믹서 백엔드는 Client가 장치를 고르지 않으면 시스템 기본 장치를 따라가고, 고르면 그 장치가 있는 동안 거기서 재생한다.
  고른 장치가 사라지면 고른 것을 잊고 기본 장치로 간다. 장치는 이름으로 구분한다(Client가 보는 값이 이름과 목록의 자리뿐이다).
- **ENG-06.13** 장치 출력이 하나도 열리지 않으면 NoSound가 대신 재생한다. 소리가 없어도 시계와 voice가 이어져, 장치가 돌아오면
  그때 들렸을 곳에서 소리가 난다(ENG-06.4의 규칙 그대로: 돌아온 장치는 NoSound가 앞서 섞어 둔 만큼 기다린 뒤에 낸다). 장치 목록이 바뀔 때와 대신한 직후 몇 번(0.5·1.5·4초) 다시 연다: 방금 꽂은 장치는 바로 열리지 않을 수 있다.
- **ENG-06.14** 쓰는 출력을 다시 열 때(장치·블록 길이·rate)는 닫은 뒤에 연다. 장치를 혼자 쥐는 출력(WASAPI 배제, ASIO)은 다른 순서로
  같은 장치를 다시 열 수 없으므로 순서를 하나로 둔다. 실패하면 재생하던 stream을 다시 연다. 다른 종류의 출력으로 갈 때만 새 출력을 먼저 연다.
  믹서 백엔드는 작은 버퍼로 돌아가려고 스스로 믹서를 다시 시작하지 않는다(시계가 0으로 돌아간다. Client의 무엇이 시계에 기대는지는 Client만 안다).

상세: [Visual2DArchitecture](Visual2DArchitecture.md), [AudioPlayback](AudioPlayback.md), [AudioOutput](AudioOutput.md#자체-믹서와-출력).

## ENG-07 검증

- **ENG-07.1** 엔진을 바꾸면 `PhantomCore.sln`을 Debug·Release x64로 코드 분석과 함께 다시 빌드하고 두 테스트 실행 파일을 돌린다. 테스트는 `PhantomCore.h`만 include한다.
- **ENG-07.2** `PhantomCore.StressClient`처럼 자원·시간이 오래 걸리는 시험은 그 경로(그리기, 오디오 등)를 바꿨을 때만 돌린다.
- **ENG-07.3** `Scripts/Verify/check_style.py`는 위반이 하나라도 있으면 실패한다. 고칠 수 없는 자리만 `// style-allow(규칙): 이유`를 단다.

상세: [Testing](Testing.md).

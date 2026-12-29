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
- **ENG-01.3** 공개 API에 D3D12·PhantomAudio 구현 전용 타입을 노출하지 않는다. 소리 라이브러리는 backend-neutral 오디오 API 뒤에 둔다.
- **ENG-01.4** 생성 헤더 `PhantomCore.h`는 커밋한다. 생성 파일 표시(`.gitattributes`)와 CI의 생성 결과 일치 검사를 둔다.
- **ENG-01.5** (구현 선택) 외부 SDK의 파일·import library·런타임 DLL을 커밋하지 않는다.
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
- **ENG-06.3** 자체 믹서와 출력은 PhantomAudio(별도 저장소)에 있고, 엔진은 그것을 하나뿐인 백엔드(`Backend/PhantomAudio`)로 쓴다.
  백엔드 인터페이스(`IAudioBackend`, factory 두 개)는 구현이 하나여도 둔다: 시험이 가짜 백엔드를 주고, ASIO가 들어올 자리다.
  FMOD는 쓰지 않는다. 배포하는 게임에 로고와 크레딧을 요구하기 때문이다. ASIO 출력은 PhantomAudio의 7단계에서 넣는다.

믹서·출력·장치의 결정(ENG-06.4~06.14)은 코드와 함께 PhantomAudio의 [Decisions](../Dependencies/PhantomAudio/Docs/Decisions.md)로 갔다.

| 엔진의 옛 ID | 내용 | PhantomAudio | 엔진에 남는 몫 |
| --- | --- | --- | --- |
| ENG-06.4 | 시계는 장치 시각, 건너뜀, clock 값 C를 섞는 시각은 stream이 바뀌어도, 장치의 지연이 바뀌어도 같다 | AUD-03.1, AUD-04.1, AUD-04.3 | clock이 멈춘 것을 clock 추정이 알아야 한다. 라이브러리가 `ClockEpoch`를 올리면 백엔드가 추정기의 기록을 새로 시작한다 |
| ENG-06.5 | sample rate는 stream의 것, voice가 살아 있으면 믹서의 rate를 지킨다 | AUD-03.2, AUD-06.1 |  |
| ENG-06.6 | 믹서 스레드는 lock·할당·대기를 하지 않는다 | AUD-03.3 |  |
| ENG-06.7 | 늘 stereo float로 섞는다 | AUD-03.4 |  |
| ENG-06.8 | 가득이면 거절하고 울리던 소리를 끊지 않는다 | AUD-03.5 |  |
| ENG-06.9 | 출력이 블록마다 지연을 알린다 | AUD-04.2 | 라이브러리가 알린 지연을 clock snapshot(`outputLatencyFrames`)에 싣는다. 지연을 알 수 없는 백엔드와 `Offline`은 0이고 `NoSound`는 자기 버퍼에 쌓인 길이다 |
| ENG-06.10 | 받아들인 시작은 반드시 소리가 난다 | AUD-03.6 |  |
| ENG-06.11 | 건너뛴 프레임은 울리던 voice만 옮긴다 | AUD-03.7 |  |
| ENG-06.12 | 기본 장치를 따라가고 고른 장치를 지킨다 | AUD-06.2 |  |
| ENG-06.13 | 아무것도 열리지 않으면 NoSound가 대신한다 | AUD-06.3 |  |
| ENG-06.14 | 다시 열 때는 닫은 뒤에 연다 | AUD-06.4 |  |

- **ENG-06.15** 엔진은 PhantomAudio를 서브모듈(`Dependencies/PhantomAudio`)로 고정하고 그 안에서 빌드해, 나온 헤더와 lib만 쓴다.
  엔진 커밋 하나가 빌드에 든 라이브러리의 판을 정해야 검증한 것과 배포한 것이 같다. `PhantomCore.lib`가 `PhantomAudio.lib`를 담아
  엔진을 쓰는 프로그램은 lib 하나만 링크한다. 라이브러리의 타입은 `Backend/PhantomAudio` 밖으로 나오지 않는다.
  디코드·속도 변환·칸 단위 읽기와 clock 추정기는 엔진에 둔다: 어느 백엔드에서도 같은 PCM과 같은 clock을 내야 하는 일이다.

상세: [Visual2DArchitecture](Visual2DArchitecture.md), [AudioPlayback](AudioPlayback.md), [AudioOutput](AudioOutput.md#phantomaudio-백엔드).

## ENG-07 검증

- **ENG-07.1** 엔진을 바꾸면 `PhantomCore.sln`을 Debug·Release x64로 코드 분석과 함께 다시 빌드하고 두 테스트 실행 파일을 돌린다. 테스트는 `PhantomCore.h`만 include한다.
- **ENG-07.2** `PhantomCore.StressClient`처럼 자원·시간이 오래 걸리는 시험은 그 경로(그리기, 오디오 등)를 바꿨을 때만 돌린다.
- **ENG-07.3** `Scripts/Verify/check_style.py`는 위반이 하나라도 있으면 실패한다. 고칠 수 없는 자리만 `// style-allow(규칙): 이유`를 단다.

상세: [Testing](Testing.md).

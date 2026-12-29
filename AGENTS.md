# PhantomCore 작업 규칙

이 저장소 전체에 적용한다. 절차(브랜치·PR·병합 요청)는 Client 저장소(YOUMU)의 `Docs/Contributing/Workflow.md`,
코드 원칙의 원본은 Client의 `Docs/Design/Principles.md`("코드 구조 원칙")다.
지시가 불명확하다고 느끼면 짐작해서 진행하지 말고 바로 묻는다(해석이 둘 이상이면 나란히 보인다). 작업 세션은 지휘 세션에 묻는다.
주간 사용량(모든 모델)이 90%에 가까워지면 새 작업을 시작하지 않고, 진행 중인 일은 커밋·push한 지점에서 멈추고 남은 일을 보고한다(Client `AGENTS.md`와 같음).
계산 시점(지연·즉시)·전파 방식·소유 구조를 바꾸는 정리는 설계 변경이다. 문서에 없어도 기존 설계로 보고, 바꾸려면 사용자에게 안을 보인다.
지휘 세션이 대신 정하지 않는다(예: `TransformNode`·`Camera`·Visual2D 그리기 순서의 게으른 전파. Client `AGENTS.md`와 같음).

## 읽는 순서

- 엔진 코드를 바꾸기 전에 `Docs/EngineOverview.md`를 읽는다. 기능·소유·소스 위치·Client 경계의 색인이다.
- 엔진과 Client를 함께 바꾸면 Client의 `AGENTS.md`와 `Docs/Architecture/ExecutionFlow.md`도 읽는다.
- 공개 기능·소유 경계·검증 규칙이 바뀌면 `README.md`, `Docs/EngineOverview.md`, 기능 문서를 함께 고친다.

## 경계

- 재사용 가능한 Windows 게임 엔진 코드만 둔다. 게임 전용 자산, Scene ID, 게임 규칙, Client 비공개 구현을 넣지 않는다.
- C++20, Visual Studio 2022, Win32, DirectX 12. 소리 라이브러리는 backend-neutral 오디오 API 뒤에 둔다.
- 사용 프로젝트는 `Engine/SDK/PhantomCore.vcxproj` 하나다. `PhantomCore.lib`를 빌드하고 단일 공개 헤더 `PhantomCore.h`를 생성한다.
- 공개 API에 D3D12·PhantomAudio 구현 전용 타입을 노출하지 않는다.
- 공개 헤더와 선언 순서는 `Engine/SDK/PublicHeaders.props` 한 곳에 적는다. 생성된 `Engine/SDK/PhantomCore.h`를 손으로 고치지 않는다.
- `Shared/`는 엔진 기능 가운데 엔진 구현 없이 쓰는 헤더를 둔다. 지금은 헤더 하나 `Shared/Contract/ContractFailure.h`(`FailContract`)다.
  표준 라이브러리만 include하고, 엔진을 쓰는 프로그램과 도메인 라이브러리가 엔진 구현 없이 `Shared`를 include 경로로 쓴다.
  공개 헤더에서는 꺾쇠로 include한다(`#include <Contract/ContractFailure.h>`: `PhantomCore.h`에 복사되지 않고 그 파일을 include한다).
- 외부 SDK의 파일·import library·런타임 DLL을 커밋하지 않는다.
- 자체 믹서·출력·장치 따라가기는 PhantomAudio 저장소(서브모듈 `Dependencies/PhantomAudio`)가 소유한다. 서브모듈 체크아웃에서 고치지 않고
  그 저장소에서 고친 뒤 gitlink를 병합된 `main` 커밋으로 올린다. 엔진은 `PhantomAudio.h`와 lib만 쓰고, 그 타입은
  `Engine/Audio/Backend/PhantomAudio` 밖으로 내보내지 않는다.

## 코드

Client의 코드 구조 원칙을 그대로 적용한다(새 코드와 기존 코드 모두). 요약과 엔진에서 다른 점:

- 소유권은 Rust처럼: 소유자 하나(값 멤버·`std::unique_ptr`), 빌린 것은 소유자보다 짧게, 소유 이전은 `std::move`,
  기본 `const`, 없을 수 있는 값은 `std::optional`. 공동 소유(`shared_ptr`, COM 참조 계수, GPU fence 완료까지 handle을
  붙잡는 프레임 자원)는 이유를 선언 옆에 적는다.
- RAII와 `Microsoft::WRL::ComPtr`를 우선한다. API가 소유를 명시하지 않은 raw pointer는 비소유다.
- 싱글턴·전역 가변 상태 금지. 프로세스에 하나인 상태는 그것을 쓰는 객체가 값 멤버로 소유한다
  (예: `D3D12Renderer`가 프레임 그리기 기록을).
  예외: 외부 라이브러리처럼 객체를 건네받지 않고 어디서든 닿아야 하는 기능(크래시·예외 처리기)의 상태는 전역으로 둔다.
  구현 파일 하나에 한 묶음으로 두고 `style-allow(global-mutable)`로 이유를 적는다
  ([프로세스 전체 상태](Docs/EngineDiagnostics.md#프로세스-전체-상태)).
- 참조는 트리 모양, 필요 없는 동적 할당 금지, enum으로 동작이 갈리면 인터페이스로 나눈다.
- 예상할 수 있는 실패는 반환값·상태로 알린다. 예외는 장치 손실 같은 실제 오류에만 쓴다.
- `if`/`while` 조건 하나에 `&&`/`||`는 두 개까지다.
- 기능 단위 실제 폴더를 유지하고 `.h`와 `.cpp`를 함께 둔다. `.vcxproj.filters` 경로를 실제 경로와 맞춘다.

## 유지할 엔진 계약

- 제한 없는 Update 루프, QPC 입력 시각, 렌더 마감(`RenderSchedule`: 실제 주사율의 1배·2배·무제한),
  독립 오디오 갱신 마감, 프레임 자원 fence 모델.
- Raw Input은 Win32 Virtual-Key 값을 그대로 쓴다. 엔진 키 enum을 추가하지 않는다.
- 마우스 절대 위치는 UI 배치용이다. 리듬 판정은 순서가 보장된 Raw Input QPC 이벤트를 쓴다.
- `SceneManager`가 Scene 팩토리와 수명 정책을 소유한다. `RegisterScene`으로 등록하고 지연된 `ChangeScene`으로 전환한다.
  Scene이 자기 자신을 지우지 않는다.
- 공용 셰이더는 `Engine/Graphics.D3D12/Shader`에 두고 빌드할 때 포함한다.
- `Engine/Core/Visual2D`의 노드·컴포넌트·입력 라우팅·9개 앵커·surface UV 매핑은 backend-neutral이다.
  월드 표시는 `Visual2DCanvas`를 조합하고 상속하지 않는다. D3D12 그리기는 `Engine/Graphics.D3D12/Visual2D`에 둔다.
- crash 때 덤프와 진단 보고(`CrashDumpService`, 장치 끊김 보고서, DRED)를 남기는 장치. Client가 사용자 PC의 crash를
  재현 없이 분석하는 바탕이다.

## 검증

명령과 옵션은 `Docs/Testing.md`다.

- 엔진을 바꾸면 `PhantomCore.sln`을 Debug·Release x64로 MSVC Code Analysis와 함께 다시 빌드한다. 새 진단은 실패다.
- 두 테스트 실행 파일을 두 구성 모두 돌린다.
  - `bin/CpuTests/x64/<Configuration>/PhantomCore.Cpu.Tests.exe`: 소리 백엔드 없이 빌드되고 CPU CI도 돌린다.
  - `bin/x64/<Configuration>/PhantomCore.Collision.Tests.exe`: 인자 없이 한 번, 이어서 `Docs/Testing.md`의 장치 옵션마다
    별도 프로세스로 한 번씩.
- 테스트는 `PhantomCore.h`만 include한다.
- 소스 파일을 추가·이동·삭제하면 기능 프로젝트, `Engine/SDK/PhantomCore.vcxproj`, 두 `.filters`, CPU 소스라면
  `Tests/PhantomCore.Cpu.Tests.vcxproj`도 고친다.
- `python Scripts/Verify/check_style.py`가 코드 원칙의 기계적 위반을 찾고, 하나라도 있으면 실패한다.
  PR 전에는 `--changed`. 위반은 고치고, 고칠 수 없는 자리만 `// style-allow(규칙): 이유`. CPU CI와 Client의 `VerifyAll.ps1`도 돌린다.
- 다른 빌드나 테스트가 PC를 쓰는 동안 시간에 민감한 장치 테스트를 돌리지 않는다(공유 검증 잠금, `Docs/Testing.md`의 병합 전 검증).
- `PhantomCore.StressClient` 같은 장시간 시험은 그 경로(그리기, 오디오 등)를 바꿨을 때만 돌린다. 새 기능·바꾼 기능은
  그 동작을 빠르게 되풀이하는 대상 시험으로 자원 해제·재할당, 재생, 버벅임을 확인한다. 건너뛴 시험은 이유를 보고한다.
- crash·장치 손실을 고치는 PR은 재발 방지 테스트(CPU 테스트나 Collision 장치 옵션)를 더한다. 자동 재현이 안 되면
  이유와 StressClient 결과를 PR에 적는다.
- 자동 검사와 사람이 한 화면·입력·청음 확인을 구분해 보고한다.

## Git

- 최신 `origin/main`에서 만든 작업 브랜치(`<세션>/<주제>`)와 자기 워크트리에서 일한다. main에 직접 커밋·push하지 않는다.
- 검증한 뒤 브랜치를 push하고 PR을 열어 지휘 세션에 병합 요청을 보낸다. 자기 PR을 병합하지 않는다.
- 엔진과 Client를 함께 바꾸면 엔진 PR을 먼저 병합하고, Client PR에서 서브모듈 gitlink를 병합된 엔진 `main` 커밋으로 올린다.
  Client gitlink와 엔진 `HEAD`가 같은지 확인한다. 병합 뒤에는 두 저장소의 `main`을 fast-forward하고 서브모듈을 sync/update한다.
- 보고할 때 정확한 커밋 ID를 적는다. 필요한 PR이 열려 있는 동안 `main`이 최신이라고 하지 않는다.
  실패한 검사·병합 충돌·브랜치 보호를 우회하지 않는다.
- Client `AGENTS.md`의 규칙(설계안 2개 먼저, 멈추고 보고할 때, 정리 주간, PR 끝 세 줄, 문서 규칙)을 그대로 적용한다.

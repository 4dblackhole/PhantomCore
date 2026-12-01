# PhantomCore 작업 규칙

이 저장소 전체에 적용합니다.

## 시작

- 새 세션에서 엔진 코드를 바꾸기 전에 `Docs/EngineOverview.md`를 읽습니다. 기능·소유·소스 위치·Client 경계·
  검증과 나머지 상세 문서의 기준 색인입니다.
- 엔진과 Client를 함께 바꾸는 작업은 변경 위치를 정하기 전에 Client 저장소의 `AGENTS.md`,
  `Docs/Contributing/Workflow.md`, `Docs/Architecture/ExecutionFlow.md`도 읽습니다.
- 주요 공개 기능·소유 경계·검증 규칙이 바뀌면 `README.md`, `Docs/EngineOverview.md`, 기능 문서를 함께 맞춥니다.

## 목적과 경계

- 이 저장소에는 재사용 가능한 Windows 게임 엔진 코드만 둡니다.
- C++20, Visual Studio 2022, Win32, DirectX 12로 빌드하고, FMOD는 backend-neutral 오디오 API 뒤에 둡니다.
- 지원하는 사용 프로젝트는 `Engine/SDK/PhantomCore.vcxproj`입니다. `PhantomCore.lib` 하나를 빌드하고
  단일 공개 헤더 `PhantomCore.h`를 생성합니다.
- 게임 전용 자산, Scene ID, 게임 규칙, Client 비공개 구현을 여기에 넣지 않습니다.
- FMOD SDK 파일·import library·런타임 DLL을 커밋하지 않습니다.

## 소스 규칙

- 기능 단위 실제 폴더를 유지하고 기능의 `.h`와 `.cpp`를 함께 둡니다. `.vcxproj.filters` 경로를 실제 경로와 맞춥니다.
- 공개 API에 FMOD·D3D12 구현 전용 타입을 노출하지 않습니다.
- Client에 공개하는 헤더와 선언 순서는 `Engine/SDK/PublicHeaders.props` 한 곳에 적고 MSBuild와
  `Engine/SDK/GenerateCoreHeader.ps1`이 함께 씁니다. 생성된 `Engine/SDK/PhantomCore.h`를 손으로 고치지 않습니다.
- RAII와 `Microsoft::WRL::ComPtr`를 우선합니다. API가 소유를 명시하지 않은 raw pointer는 소유하지 않는 포인터입니다.
- 소유권은 Rust처럼 분명히 합니다(사용자 결정 11-29). 새 코드와 기존 코드 모두에 적용합니다(사용자 결정 11-30).
  기존 코드는 12-01~02에 정리했고, 남은 위반은 스타일 검사의 기준치로 관리하며 줄여 갑니다.
  - 자원마다 소유자는 하나(값 멤버·`std::unique_ptr`)입니다. 공동 소유(`std::shared_ptr`, COM 참조 계수, GPU fence 완료까지
    handle을 붙잡는 프레임 자원)는 수명이 정말 여럿에게 묶일 때만 쓰고, 누가 왜 함께 소유하는지 선언 옆에 적습니다.
  - 빌린 참조·비소유 포인터·`span`·`string_view`는 소유자보다 오래 두지 않습니다. 호출보다 오래 남는 곳(멤버, 콜백,
    다른 스레드)에 보관하면 소유자가 더 오래 사는 근거를 선언 옆에 적습니다.
  - 소유를 넘기는 인자는 값·`std::unique_ptr`로 받고 `std::move`로 넘깁니다. 기본은 `const`이고, 가변 상태는 소유자만 고칩니다.
  - 없을 수 있는 값은 `std::optional`로 두고, 예상할 수 있는 실패(취소, 없을 수 있는 파일, 아직 준비되지 않음)는
    예외가 아니라 반환값·상태로 알립니다. 예외는 장치 손실 같은 실제 오류에만 씁니다.
- 싱글턴과 전역 가변 상태를 두지 않습니다(사용자 결정 11-30). 프로세스에 하나인 상태는 그것을 쓰는 객체(예: `D3D12Renderer`가
  프레임 그리기 기록을)가 값 멤버로 소유합니다.
- 참조는 트리 모양으로 두고 순환시키지 않습니다. 필요 없는 동적 할당을 하지 않고, enum 값에 따라 동작이 갈리면 `switch`를 늘리지 않고
  인터페이스로 나눕니다(Client 저장소 `Docs/Design/Principles.md`의 코드 구조 원칙과 같습니다).
- 제한 없는 Update 루프, QPC 입력 시각, 렌더 마감(`RenderSchedule`: 실제 주사율의 1배·2배·무제한), 독립 오디오 갱신 마감,
  프레임 자원 fence 모델을 유지합니다.
- Raw Input은 Win32 Virtual-Key 값을 그대로 씁니다. 엔진 키 enum을 추가하지 않습니다.
- `SceneManager`가 Scene 팩토리와 수명 정책을 소유합니다. `RegisterScene`으로 등록하고 지연된 `ChangeScene`으로 전환하며,
  Scene이 자기 자신을 지우게 하지 않습니다.
- 공용 셰이더는 `Engine/Graphics.D3D12/Shader`에 두고 빌드할 때 포함합니다.
- `Engine/Core/Visual2D`의 노드·컴포넌트·입력 라우팅·9개 앵커·surface UV 매핑은 backend-neutral로 유지합니다.
  월드 표시는 `Visual2DCanvas`를 조합하며 상속하지 않습니다. D3D12 그리기는 `Engine/Graphics.D3D12/Visual2D`에 둡니다.
- 마우스 절대 위치는 UI 배치용 데이터입니다. 리듬 판정은 계속 순서가 보장된 Raw Input QPC 이벤트를 씁니다.
- 함수가 커져도 읽기 쉽게 유지합니다. 여러 동작을 하면 동작마다 이름 있는 도우미·private 함수로 뽑습니다.
  길어도 하나의 응집된 동작이면 의미 있는 단계 경계마다 의도와 필요한 순서를 짧게 설명하고,
  코드를 되풀이하는 주석은 달지 않습니다.
- 새로 쓰거나 고치는 `if`/`while` 조건에는 `&&`/`||`를 두 개까지 씁니다. 더 길면 조기 반환, 이름 붙인 `bool`,
  술어로 나누고 평가 순서와 부작용을 유지합니다.

## Git

- 작업은 최신 `origin/main`에서 만든 작업 브랜치(`<세션>/<주제>`)와 자기 워크트리에서 합니다. main에 직접 커밋·push하지
  않습니다. 절차(병합 요청 형식, 지휘 세션의 병합)는 Client 저장소의 `Docs/Contributing/Workflow.md`를 따릅니다.
- 검증한 뒤 브랜치를 push하고 PR을 열고 지휘 세션에 병합 요청을 보냅니다. 자기 PR을 병합하지 않습니다.
- 엔진과 Client를 함께 바꾸면 엔진 PR을 먼저 병합하고, Client PR에서 서브모듈 gitlink를 병합된 엔진 `main` 커밋으로
  올립니다. Client gitlink와 체크아웃된 엔진 `HEAD`가 같은지 확인합니다.
- 병합 뒤에는 두 저장소의 `main`을 fast-forward하고 Client에서 서브모듈을 재귀적으로 sync/update합니다.
  보고할 때 정확한 커밋 ID를 적습니다.
- 필요한 PR이 열려 있는 동안 `main`이 최신이라고 하지 않습니다. 실패한 검사·병합 충돌·브랜치 보호를 우회하지 않고
  막힌 이유를 보고합니다. 동기화하면서 관련 없는 작업 파일을 보존합니다.

## 검증

엔진을 바꾸면 `PhantomCore.sln`을 Debug와 Release x64로 MSVC Code Analysis와 함께 다시 빌드하고, 새 진단은 실패로 봅니다.
두 테스트 실행 파일을 두 구성 모두 실행합니다.

- `bin/CpuTests/x64/<Configuration>/PhantomCore.Cpu.Tests.exe`: FMOD 없이 빌드되며 CPU CI 워크플로도 실행합니다.
- `bin/x64/<Configuration>/PhantomCore.Collision.Tests.exe`: 인자 없이 한 번, 이어서 `Docs/Testing.md`에 적힌 장치 옵션마다
  한 번씩 실행합니다. 옵션마다 별도 프로세스로 실행합니다.

테스트는 `PhantomCore.h`만 include합니다. 소스 파일을 추가·이동·삭제하면 기능 프로젝트, `Engine/SDK/PhantomCore.vcxproj`,
두 `.filters` 파일, CPU 소스라면 `Tests/PhantomCore.Cpu.Tests.vcxproj`도 고칩니다.
다른 빌드나 테스트가 PC를 쓰는 동안 시간에 민감한 장치 테스트를 돌리지 않습니다(Client 저장소의 공유 검증 잠금 참고).

코드 구조 원칙(Rust식 소유권, 트리 참조, 정상 실행 예외 금지, 싱글턴 금지 등) 가운데 기계적으로 찾을 수 있는 위반은
`python Scripts/Verify/check_style.py`가 파일별 기준치(`style-baseline.json`)보다 늘지 않게 막습니다. PR 전에는 `--changed`로
바꾼 파일만 보고, 정말 필요한 자리는 `// style-allow(규칙): 이유`를 답니다. 규칙과 못 잡는 것은 `Docs/Testing.md`의 스타일 검사에 있습니다.
CPU CI와 Client 저장소의 `VerifyAll.ps1`도 이 검사를 돌립니다.

`PhantomCore.StressClient`처럼 자원·시간이 오래 걸리는 시험은 그 경로(그리기, 오디오 등)를 바꿨을 때만 돌립니다(사용자 결정 12-02).
새 기능·바꾼 기능은 그 동작을 빠르게 되풀이하는 대상 시험(임시 코드나 숨은 경로)으로 자원 해제·재할당, 재생, 버벅임을 확인하고,
건너뛴 장시간 시험은 이유와 함께 보고합니다. 일반 검증(Code Analysis 빌드, 두 테스트 실행 파일)은 엔진을 바꿀 때마다 그대로 합니다.
자동 검사와 사람이 한 화면·입력·청음 확인을 구분해 보고합니다.

## 품질 관리 규칙

Client 저장소 `AGENTS.md`의 "품질 관리 규칙"(하드코딩 방지, 상수 이름, 설계안 2개 먼저, 조기 경보, 정리 주간, PR 끝 세 줄)을 이 저장소에도
그대로 적용합니다(사용자 요청 12-02). 엔진에서는 다음을 더합니다.

- 모듈 책임과 의존 방향은 `Docs/EngineOverview.md`에 유지하고, 바꾸는 PR은 이 문서도 함께 고칩니다.
  — 왜: 새 세션이 엔진 전체를 읽지 않고 경계를 알기 위해서입니다.
- crash 때 덤프와 진단 보고(`CrashDumpService`, 장치 끊김 보고서, DRED)를 남기는 장치를 유지합니다.
  — 왜: Client가 사용자 PC의 crash를 재현 없이 분석하는 바탕이기 때문입니다.
- crash·장치 손실을 고치는 PR은 재발 방지 테스트(CPU 테스트, 또는 `Docs/Testing.md`의 Collision 장치 옵션)를 함께 더합니다.
  자동으로 재현할 수 없으면 그 이유와 `PhantomCore.StressClient` 결과를 PR에 적습니다.
  — 왜: 10-14의 GPU 멈춤처럼 6주 동안 숨은 회귀를 다시 들이지 않기 위해서입니다.

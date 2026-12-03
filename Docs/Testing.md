# CPU 테스트와 장치 통합 테스트

`Tests/PhantomCore.Cpu.Tests.vcxproj`는 Camera·충돌·입력·Visual2D 트리/위젯/표면과
화면 관리자, 모의 mixer로 돌리는 오디오 clock 추정기의 CPU 계약을 검사합니다. 테스트는 공개 `PhantomCore.h`만 사용하며,
기존 SDK 테스트와 동일한 테스트 본문 및 실제 엔진 CPU 소스를 빌드합니다.
별도 엔진 동작이나 테스트용 오디오 backend를 제공하지 않습니다.

이 프로젝트는 통합 SDK 프로젝트를 참조하지 않고 FMOD 헤더·import library·DLL을
사용하지 않습니다. 공개 헤더는 SDK와 같은 manifest와 생성기로 구성별 중간 디렉터리에 만듭니다.
전체 SDK 빌드와 같은 출력 파일에 동시에 쓰지 않습니다.
Windows SDK와 MSVC v143/C++20은 필요합니다. DirectX 수학 기반 CPU 질의가 포함되며,
실제 그래픽 장치나 오디오 장치를 초기화하지 않습니다.

x64 Developer PowerShell에서 구성별로 실행합니다.

```powershell
foreach ($configuration in 'Debug', 'Release') {
    msbuild Tests/PhantomCore.Cpu.Tests.vcxproj /m /t:Rebuild `
        /p:Configuration=$configuration /p:Platform=x64 /p:RunCodeAnalysis=true
    if ($LASTEXITCODE -ne 0) { throw 'CPU test build failed' }
    & "./bin/CpuTests/x64/$configuration/PhantomCore.Cpu.Tests.exe"
    if ($LASTEXITCODE -ne 0) { throw 'CPU tests failed' }
}
```

산출물은 FMOD 런타임을 복사하는 통합 테스트와 별도 디렉터리에 생성됩니다.
[CPU CI](../.github/workflows/cpu-tests.yml)는 Debug·Release에서 존재하지 않는
`FmodRoot`를 명시해 빌드하고 실행합니다.

`Tests/PhantomCore.Collision.Tests.vcxproj`는 통합 SDK를 사용합니다. 기본 실행은
공유 CPU 검사와 실제 FMOD NoSound 서비스 기반 재생 관리 검사를 모두 수행합니다.
장치를 쓰는 검사는 옵션 하나씩 별도 프로세스로 실행합니다.

| 옵션 | 검사 내용 |
| --- | --- |
| `--input-state` | 순서 있는 Raw Input 이벤트·키 전이·버퍼 재사용 |
| `--texture-lifetime` | 텍스처 변경 권한, descriptor 상한·재사용, fence 수명 |
| `--texture-assets <자산 루트>` | 지정한 WIC 이미지 전체의 등록·재사용·Canvas 렌더링 |
| `--text-rendering` | 글꼴·배치 캐시·아틀라스 회수와 GPU 진단 |
| `--text-boundaries` | 글자 경계값: 거절하는 값(크기·영역·굵기·글꼴 없음·프레임 밖), 잉크 없는 글자와 깨진 문자열, 10만 자 한 줄, 아주 작은 크기와 DirectWrite가 그림을 만들지 않는 큰 크기, 아틀라스 한 장과 폭이 거의 같은 글자, 빈 clip과 NaN·무한대, 배치 캐시 2,048개와 2,049개 |
| `--text-pixels` | 글자 합성 픽셀 |
| `--window-width` | 창 폭만 바뀔 때 요소 크기와 정렬 위치의 픽셀 |
| `--visual2d-pixels` | Canvas의 사각형·이미지·글자 합성 순서와 깊이, 월드 패널 |
| `--pixel-images` | CPU 픽셀 이미지의 화면 색, 잘못된 크기 거부, 용량 상한, 놓은 칸의 프레임 링 뒤 재사용과 새 픽셀 |
| `--file-images` | Descriptor 힙보다 많은 파일 이미지(4,200장)를 로드·해제로 통과, 놓은 경로의 새 handle·크기, 화면 등록의 해제, 깨진 파일 거부, 재사용 칸의 새 픽셀과 놓은 이미지의 빈 그리기 |
| `--image-readback` | 완료 프레임의 RGBA 읽기와 취소 |
| `--draw-statistics` | 성능 표본의 프레임당 draw 수 |
| `--heap-binds` | 화면·off-screen Canvas에서 이미지와 글자를 번갈아 그려도 한 프레임의 `SetDescriptorHeaps`가 한 번 |
| `--render-rate` | 실행 중 렌더 속도 모드 전환: 기준 속도의 1배·2배에서 Render 횟수, 무제한에서 Update마다 Render |
| `--scene-manager` | 지연 전환, 보존 정책과 종료 순서 |
| `--window-control` | 창 크기 변경, 창 모드(테두리·가운데 배치·모니터 채움), 창 위치(지정·되돌림·끌어 옮김), 해상도 조회 |
| `--audio-clock` | 기본 출력에서 스냅샷 400개의 흔들림: 날 DSP clock 짝짓기와 `CaptureClockSnapshot` 비교 |
| `--headless-error` | 숨김 실행의 Update 예외 정리 |
| `--device-loss` | 진단 받는 쪽의 시작 기록과 성능 표본, 일부러 제거한 그래픽 장치의 보고서(실패한 호출·제거 사유·프레임), 보고서 → Client 종료 → 치명적 오류 순서, 장치 제거 추가 정보(DRED) 켬·끔, GPU 크래시 덤프를 요청했지만 라이브러리가 없을 때의 기록 |
| `--graphics-options` | 그래픽 장치 시험 설정: 기본값(버퍼 2장, 검증 기록 없음), 찢어짐 끔·버퍼 3장·대기 가능 swap chain에서 창 크기 변경 뒤 계속 표시, WARP 어댑터, 없는 어댑터 번호의 기본값 복귀, 디버그 레이어·GPU 기반 검증에서 오류 0건과 요약·살아 있는 객체 보고(디버그 레이어가 없는 PC에서는 검증 단계를 건너뛰었다고 출력). 검증은 프로세스 전체라 마지막에 실행 |
| `--main-loop-watch` | 메인 루프 멈춤 감시: 계속 도는 루프와 창 메시지 루프로 붙잡힌 루프는 알리지 않음, 멈춘 Update는 멈춤 한 번·풀림 한 번, 감시 스레드에서 알림 |
| `--background-work` | 메인 루프 밖의 작업 표시(`BackgroundWork`): 진행 중인 덩어리의 이름·스레드 목록, 시작·끝 알림과 결과(성공·실패·취소, 예외는 실패), 표 한도 32개, 관찰은 한 번에 하나만 |
| `--thrown-exceptions` | 시험 전용 예외 계수(`ThrownExceptionWatch`): 다른 스레드를 포함한 이 프로그램의 throw를 형식·`what()`·스택과 함께 셈, 다시 던지기(`throw;`, `std::rethrow_exception`)는 한 번 더 셈, 기록은 처음 16개, 한 번에 하나만 |
| `--crash-dump` | 크래시 덤프: 자식 프로세스의 구조적 예외·스택 넘침·`std::terminate`·순수 가상 호출·잘못된 인자마다 덤프 파일과 관찰자 통지, 요청한 덤프와 보관 개수 한도. 임시 폴더 사용 |
| `--pcm-blocks [경로]` | 음원을 칸으로 나눠 푼 것이 통째로 푼 것과 샘플까지 같은지, 천천히 채우는 속도, 이동·멈춤·해제 |
| `--block-playback [경로]` | 칸을 3초로 줄여 소리 없는 장치로 실제 재생하고, 칸이 여러 번 바뀌는 동안 믹서에서 나온 소리가 원본과 샘플까지 같은지(끊김·밀림·되풀이 없음), 2배속에서 샘플이 모자라지 않는지. 30초쯤 걸림 |
| `--audio-pcm [경로]` | 공통 PCM 디코딩과 고정 속도 변환, Media Foundation WAV 반복 디코드(같은 샘플·핸들 증가 없음), 비동기 Clip 로딩 취소(Ready가 되지 않음·Voice 없음·같은 파일 다시 열기·완료와 겹친 취소·retire 해제·로딩 중 해제, 이 모두에서 던진 예외 0개), 비동기 소리 읽기가 표시된 작업 하나로 알려짐 |

이 프로젝트와 전체 솔루션의 빌드에는 FMOD SDK가 필요합니다. CPU CI 통과는 실제
GPU·오디오 실행의 검증을 대신하지 않습니다.

`--texture-lifetime`은 렌더 스레드·현재 관리자 세대의 변경 권한, 같은 handle append와 기존
슬롯 보존, 이전 세대 handle 해제 후 새 heap 격리, descriptor 상한·재사용·fence 수명을 검사합니다.
독립된 엔진 실행은 각각 새 스레드에서 수행합니다.

`--texture-assets <자산 루트>`는 명시한 경로의 WIC 이미지들을 모두 등록하고 같은 경로의 handle
재사용·크기를 확인한 뒤 실제 Canvas로 렌더링합니다. 게임 자산 경로를 엔진에 내장하지 않습니다.
두 검사는 공개 SDK만 사용하며 GPU 오류·손상 진단의 수집 성공/불가/실패를 구분합니다.
진단 수집 불가는 오류가 없다는 검증을 뜻하지 않습니다.

새 CPU 구현 의존성이 생기면 CPU 프로젝트의 소스/필터 목록도 함께 갱신하고,
장치 초기화가 필요한 검사는 통합 실행 경로에 둡니다.

## 글자 스트레스

`PhantomCore.StressClient`의 `--kind text-*` 네 가지는 게임이 보이는 양을 크게 넘는 글자를 그립니다(사용자 요청 12-03).
글자 그리기(`Engine/Graphics.D3D12/Text`)나 그것이 쓰는 Descriptor 힙·프레임 자원을 바꿨을 때만 돌립니다.

| 종류 | 하는 일 | 볼 것 |
| --- | --- | --- |
| `text-pages --peak N` | 가장 큰 글리프 그림(160픽셀)을 N글자까지 늘리고(약 2,000글자부터 64장 한도), 유지하고, 가장 새 장의 글자 하나만, 이어서 아무것도 안 그리고 되풀이 | 장 수가 16장으로 돌아오는지, `blocks`, `vram` |
| `text-mass --peak N` | 한 프레임에 그리는 글자를 N개까지 두 배씩 늘리고 비우기를 되풀이 | 멈춤(`longest`), `private` |
| `text-blink` | 글자 화면 전체를 프레임마다 보이기·숨기기 | `private`·`handles`·`vram`이 늘지 않는지, `raster` 0 |
| `text-churn` | 프레임마다 글자 400개를 지우고 다른 글자·크기·굵기로 새로 만들기 | `private`·`handles`·`vram`이 늘지 않는지 |

네 가지 모두 기준 글자를 2초마다 그려 화면 픽셀이 처음과 같은지 비교합니다. 종료 코드는 정상 0, 장치 손실 2, 픽셀이 다르거나 오류로 끝남 3입니다.
1초마다의 값은 `--out` 폴더의 `engine.log`에 있습니다. `--hidden`이면 창을 띄우지 않습니다.

```powershell
bin\x64\Release\PhantomCore.StressClient.exe --out build\stress\blink --kind text-blink --seconds 120 --rate unlimited --hidden
bin\x64\Release\PhantomCore.StressClient.exe --out build\stress\churn --kind text-churn --seconds 120 --hidden
bin\x64\Release\PhantomCore.StressClient.exe --out build\stress\pages --kind text-pages --peak 3500 --seconds 120 --hidden
bin\x64\Release\PhantomCore.StressClient.exe --out build\stress\mass --kind text-mass --peak 4000000 --seconds 90 --hidden
```

## 스타일 검사

`Scripts/Verify/check_style.py`는 코드 구조 원칙을 어긴 자리 가운데 기계적으로 찾을 수 있는 것을 셉니다(사용자 요청 12-02).
- 범위는 `style-config.json`이 정합니다: `Engine/`, 서드파티·생성 셰이더·생성 `PhantomCore.h` 제외.
- Client 저장소(YOUMU)에 같은 파일이 있습니다. 규칙 표와 못 잡는 것은 그쪽 `Docs/Contributing/Verification.md`의 스타일 검사에 있습니다.
- 세는 것: 싱글턴·함수 안 가변 `static`·전역 가변 상태, 이유 주석 없는 `shared_ptr`·raw pointer 멤버, `new`·`.release()`,
  `throw`·`catch`, `mutable` 멤버, `const_cast`, bool+out 오류 인자, `-1` sentinel 기본값, `switch`.

**기준치(ratchet)**
- 처음 도입할 때 남아 있던 자리는 파일·규칙별 기준치(`style-baseline.json`)로 둡니다.
- 기준치보다 늘면 실패합니다. 새 파일의 기준치는 0입니다.
- 줄면 `--update-baseline`으로 낮춰 같은 PR에 커밋합니다. 이 명령은 기준치를 낮추기만 합니다.
- 정말 필요한 자리(실제 오류의 `throw`, OS API가 요구하는 `const_cast` 등)는 그 줄이나 바로 윗줄에 `// style-allow(규칙): 이유`를 답니다.

```powershell
python Scripts/Verify/check_style.py --changed      # PR 전: origin/main과 다른 파일과 새 파일만
python Scripts/Verify/check_style.py                # 전체(CPU CI와 Client VerifyAll이 돌림)
python Scripts/Verify/check_style.py --self-test    # 규칙마다 일부러 넣은 위반을 잡는지
```

문법을 정확히 분석하지 않으므로 오탐이 적은 쪽으로 좁혔습니다. 다음은 잡지 못해 리뷰에서 봅니다.
- 참조 순환
- `new` 밖의 동적 할당과 프레임마다 되풀이되는 할당
- `switch`가 enum으로 동작을 가르는지 여부
- 괄호로 초기화한 전역(`T g(1);`)
- 참조·`span`·`string_view` 멤버의 수명 근거
- 이유 주석의 내용이 맞는지
- `const` 기본(clang-tidy `misc-const-correctness`로 봄)

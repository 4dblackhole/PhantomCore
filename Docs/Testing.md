# CPU 테스트와 장치 통합 테스트

테스트는 공개 `PhantomCore.h`만 include한다. 본문은 `Tests/App`, `Tests/Audio`, `Tests/Collision`, `Tests/Text`에 있다.

| 프로젝트(`Tests/`) | 산출물 | 필요한 것 | 용도 |
| --- | --- | --- | --- |
| `PhantomCore.Cpu.Tests` | `bin/CpuTests/x64/<구성>/` | MSVC v143, Windows SDK | CPU 계약. [CPU CI](../.github/workflows/cpu-tests.yml)가 실행 |
| `PhantomCore.Collision.Tests` | `bin/x64/<구성>/` | GPU·오디오 장치 | 통합 SDK와 장치 경로 |
| `PhantomCore.StressClient` | `bin/x64/<구성>/` | GPU | 스트레스. 검증 절차 밖 |

## CPU 테스트

믹서·출력·WASAPI의 시험은 코드와 함께 PhantomAudio로 갔다(`Dependencies/PhantomAudio/Docs/Testing.md`, 그 저장소의 `VerifyAudio.ps1`이 돌린다).

- 검사: Camera·충돌·입력·Visual2D 트리/위젯/표면·화면 관리자, 오디오 clock 추정기(모의 mixer, clock이 멈춘 뒤에는 기록을 새로 시작해야 제자리, 재생한 만큼만 섞는 장치에서는 주기 128~1024에서 날값의 평균과 0.1 ms 안), `SampleChannelRing`(가짜 handle: round robin, 끝난 칸, 모든 칸 제어, 거절한 칸, 일시정지된 앞 칸 멈춤, 가장 새 칸을 뺀 일시정지, RAII, 10만 번 시작),
  `RenderSchedule`,
  그림 밉 사슬(단계 크기·바이트, 면적 평균, 홀수 변, 알파 가중 색, 투명 가장자리, 알파 0 칸의 색 유지, 반올림, 작은 버퍼 거부), 필요 크기로 읽기(크기 단계,
  디코드 크기, 단계를 맡는 그림), 그림 파일 디코드(`ImageFileDecodingTests`: 단계별 크기와 줄임 표시, 알파 8 색조 유지,
  투명 가장자리 색, 없는 파일, 파일의 크기·수정 시각을 픽셀과 함께 돌려줌, 헤더로 미리 아는 크기·줄임·단계 수가 디코드 결과와 같음,
  열 수 없는 파일의 이유가 디코드와 같음), 그림 읽기 worker(`ImageReadQueueTests`: 끝나는 순서와 내용, 대체 파일, 기다리는·디코드 중인·끝난 읽기 취소,
  끝난 픽셀 128 MiB에서 멈추고 가져가면 이어 읽음, 읽기 200개를 남긴 소멸, 시작·취소·가져가기 4,000번에 잃거나 두 번 주거나 취소한 것을 준 읽기 0), PNG 쓰기(`ImageFileEncodingTests`: 왕복 픽셀·알파 버림, 홀수 크기, 덮어쓰지 않음,
  임시 파일 없음, 새 폴더, 크기가 맞지 않는 픽셀, 새 파일을 막은 폴더의 접근 거부, 200번 저장), 놓인 그림 보관(`ReleasedImageCacheTests`: LRU와
  장 수·바이트 한도, 경로·단계, 바뀐 파일, 프레임 링을 지난 칸, 20만 번 되풀이에 할당 0(Release·QA), 파일 크기·수정 시각 읽기), 프레임 fence(`FrameFenceTests`: 기록 중·제출·완료, 기록 중에 다른 값이 signal되거나 장치가 제거돼도 그 프레임은 끝나지 않음, 버린 프레임, 10만 프레임), 화면 관리자 별칭(모든 단계, 단계로만 등록한 경로 거부),
  글자 편집(`Tests/Text`: 버퍼·키 표·경계·caret 위치), Win32 글자 메시지 변환(가짜 IMM), 입력칸·키보드 포커스(가짜 호스트),
  게으른 갱신(`TestLazyWorkIsDoneOnRead`: setter를 여러 번 부르고 읽어 계산 횟수가 읽을 때 한 번뿐), 월드 행렬·그리기 순서 유지(체인 100단·자식 2,000개), 컨트롤 공통·스크롤 영역·스크롤바·겹침 층과 짧은 스트레스(`Visual2DControlsTests`), 목록·드롭다운·검색(부분 일치·낱말·전각 공백·악센트·키릴·전각 대문자·한글 자모·조합 중 거르기·결과 없음·Esc 두 번·목록 안 누르기·칸 이동)과 짧은 스트레스(항목 1만 개 검색 포함, `Visual2DDropdownTests`), 버튼·그림 조각·스위치·탭(꺼진 탭·채운 탭·테두리)·슬라이더(그림·손잡이 크기·상태)·숫자 상자(정수·실수 step, 범위 양 끝, 자리 반올림·표시, 끌기·휠·↑↓·입력·Enter·Esc·포커스 잃음, 끌기 취소·숨김, 비활성, 캡션·단위 누르기, 큰 정수)와 짧은 스트레스(`Visual2DButtonTests`), 툴팁(시간, 자리, 띠, 멈춘 포인터에서는 바뀐 때만 찾기)·dwell 이벤트(시간 경계, 부모와 자식, 시간 바꾸기, 숨김·꺼짐·삭제·스크롤·가림·`Reset`, 처리기가 지우기·열기, 겹친 듣는 노드 100개 도착 2,000회, 노드 2만 개 위에 멈춘 Update 10만 회)·팝업 메뉴(오른쪽 글·체크·꺼진 항목, 열고 닫기 100회)·흐르는 글자·줄바꿈과 힌트 1,000개 스트레스(`Visual2DHintTests`), 대화상자 틀·맞춤 배율·크기 변경·Enter/Esc 버튼·겹침 순서·닫을 때 정리·층이 닫을 때 `Dismissed`·주인 제거와 열고 닫기 1만 회, 노드 2,000개 위 프레임 1만 회(`Visual2DModalTests`),
  실패한 단계 되돌리기(`ScopeGuardTests`: 예외와 일찍 돌아감에 한 번, `Dismiss` 뒤 없음, 앞서 만든 객체보다 먼저, 캐시 두 곳의 되돌림),
  빌린 포인터(`BorrowedTests`: 빌림·복사·이동·대입·자기 대입·변환·리셋 뒤 빌림 수, 두 스레드 10만 회, 대상 1만 개 10회, 검사 안 함의
  크기·trivially copyable, 자식 프로세스(`--borrow-violation <종류>`)로 힙·지역 대상 소멸, 복사가 남은 소멸, 빌림 둘, 빈 역참조는
  보고 줄과 함께 멈추고 먼저 리셋하면 통과. 엔진 대상: 노드·Canvas 빌림 수, null 포인터 빌림, Update 중 자기 제거, 빌린 노드·부모
  제거·Update 중 미뤄진 제거·Canvas 소멸 위반, 노드 1만·2만 개를 빌리고 놓는 시간이 거의 선형, 그 뒤 Canvas가 모두 없앰).
  계약 위반([계약 위반 시험](#계약-위반-시험)의 CPU 표).
- SDK 프로젝트를 참조하지 않고 엔진 CPU 소스를 직접 빌드한다. 소리 백엔드와 장치를 쓰지 않는다. 본문은 통합 테스트와 공유한다.
- CPU CI는 Debug·Release·QA를 빌드·실행하고 스타일 검사도 돌린다. 실제 GPU·오디오 검증을 대신하지 않는다.
- CPU 소스를 더하면 이 프로젝트의 소스·필터 목록도 고친다. 장치가 필요한 검사는 통합 테스트에 둔다.

```powershell
msbuild Tests/PhantomCore.Cpu.Tests.vcxproj /m /t:Rebuild /p:Configuration=Debug /p:Platform=x64 /p:RunCodeAnalysis=true
./bin/CpuTests/x64/Debug/PhantomCore.Cpu.Tests.exe    # Release·QA도 같게
```

## 장치 통합 테스트

`PhantomCore.Collision.Tests.exe`를 인자 없이 한 번(CPU 검사 + `NoSound` 재생 관리, 선택 기능이 없는 가짜 백엔드), 이어서 옵션마다 별도 프로세스로 한 번씩 돌린다.
다른 빌드·테스트가 PC를 쓰는 동안에는 돌리지 않는다.
계약 위반 시험은 [아래 표](#계약-위반-시험)다.

| 옵션 | 검사 |
| --- | --- |
| `--input-state` | Raw Input 이벤트 순서·키 전이·버퍼 재사용, 키·휠을 뺀 복사본과 포인터를 뺀 복사본 |
| `--texture-lifetime` | 텍스처 변경 권한(다른 스레드는 계약 위반), descriptor 상한·재사용, 프레임 없이 세트 200개를 만들고 놓아도 블록이 돌아옴, 가득 찬 heap(새 세트·Visual2D 그림·렌더 타깃이 이유를 받고 계속, 놓은 블록 재사용), 세대 격리(이전 세대 세트는 계약 위반), fence 수명. `PlaneTargetTests`: 가득 찬 heap에서 새 평면 Canvas는 그려지지 않고(Debug·QA는 `NO SLOT` 표시) 타깃이 있는 평면은 그대로, 기록은 상태마다 한 줄, 하나 놓으면 다음 프레임에 그려짐, 크기가 바뀐 평면은 옛 타깃의 descriptor가 돌아오면 복귀, 시작할 때 표시가 쓰는 블록(Debug·QA 1, Release 0) |
| `--texture-assets <자산 루트>` | 그 폴더의 WIC 이미지 전체 등록·handle 재사용·Canvas 렌더링 |
| `--text-rendering` | 글꼴·배치 캐시·아틀라스 회수, GPU 진단 |
| `--text-boundaries` | 글자 경계값: 거절하는 값 17가지(각각 계약 위반), 읽지 못하는 글꼴(진단 한 줄, 그리지 않고 계속), 깨진 문자열, 10만 자, 극단 크기, 빈 clip·NaN, 배치 캐시 2,048/2,049개 |
| `--text-caret` | DirectWrite caret stop: 0~끝, 증가, 끝 x = 측정 폭, 서로게이트 쌍·결합 문자는 한 클러스터 |
| `--text-pixels` | 글자 합성 픽셀 |
| `--window-width` | 창 폭만 바뀔 때 요소 크기·정렬 픽셀 |
| `--visual2d-pixels` | Canvas 합성 순서·깊이, 월드 패널, 그림의 90° 회전(네 방향과 4·5, uv로 고른 부분, 가로로 긴 `bounds`, 회전 0) |
| `--pixel-images` | CPU 픽셀 이미지: 색, 잘못된 크기 거부(0, 16384를 넘는 변, 바이트 수), 용량 상한, 칸 재사용. 프레임마다 그림 9장(업로드 버퍼 하나보다 큰 그림, 프레임을 기다리지 않는 큰 묶음 포함)을 모두 바꿔도 그 프레임부터 제 픽셀. 이어서 놓은 칸이 돌아오는 때: 기록 중인 프레임에서는 거절, GPU가 일하는 동안 거절하고 끝나면 다음 프레임 전에 돌려줌(그리던 프레임의 픽셀 그대로), 최소화해 렌더링이 멈춘 동안 모든 칸을 한꺼번에 놓고 다시 잡기(픽셀 128칸 20번, 파일 200칸 3번, 블록 수 그대로), 픽셀 그림 300번과 파일 200개(블록 수 그대로). 창을 잠깐 최소화한다 |
| `--canvas-images` | 캔버스 이미지: 겹친 반투명·둥근 사각형이 바로 그린 것과 채널마다 1 안, 반투명 tint, 잘못된 크기 거부, 이미지 안의 이미지, 프레임마다 새로 바꾸기 400번, 한꺼번에 300장을 만들고 놓은 뒤 렌더 타깃 칸과 블록이 처음 수로 돌아옴 |
| `--file-images` | 파일 이미지 4,200장 로드·해제(대부분 읽히기 전에 놓음), 재사용 칸, 없는 파일 거부, 가득 찬 힙에서 읽는 중인 4,000장을 한 번에 마침. 이어서 worker 읽기: 빌린 프레임에는 크기만 있고 그리지 않다가 몇 프레임 뒤 그려짐, 읽는 중인 그림을 함께 쓰는 `ImageLease`와 작은 단계, 읽기 전에 끝난 `ImageLease`(보관 없음, 다시 빌리면 새 handle), 열 수 없는 파일의 대체 그림과 경로 등록, 읽기 전에 지워진 파일(대체 없음: 나중에 실패·기록 한 줄·그리지 않음, 대체 있음: 대체 그림·보관 없음), 512장을 한 프레임에 빌리면 여러 프레임에 나눠 업로드·`FinishImageLoads`는 한 번에, 최소화 중 읽기, 96개 파일을 2,880번 빌리고 놓기(크기·색·블록 수), 읽기를 남긴 종료. 창을 잠깐 최소화한다 |
| `--image-leases` | `ImageLease`로 descriptor가 찰 때까지 채우기·모두 놓기·다시 채우기(같은 수), 받기·끝내기 1만 회(프레임마다 sprite가 짝의 한쪽 그림을 그리고 다른 쪽 `ImageLease`는 끝남), 원본 읽기의 칸을 함께 쓰는 작은 단계가 원본의 `ImageLease`가 끝나고 프레임 링이 지나도 그려짐·그 뒤 다시 채우기(같은 수), 놓은 그림을 그린 수 0(남겨 둔 sprite는 셈). 이어서 놓인 그림 보관: 다시 받기(새 handle, 읽기 없음), 바뀐·깨진·지운 파일, 함께 쓰는 칸과 단계, 그리던 프레임이 끝나기 전에 밀려난 칸, 한도 4배의 파일을 4,000번 받고 놓기(한도·블록 수), descriptor 블록이 적을 때 보관한 칸에 읽기, 다시 시작한 엔진, 한도 없음 |
| `--image-mipmaps` | 파일 텍스처의 밉 단계 수(홀수 크기 포함, 픽셀 그림·렌더 타깃은 1), 8배 줄여 그린 줄무늬 평균·투명 가장자리 색, 40×40 반 픽셀에 그린 줄무늬 회색·알파 블리드 가장자리(두 단계 사이), 1×1·1×300·300×1·257×129 단색을 작게 그린 색, 4096²을 256 단계로 읽은 256² 칸에 1×1, 그 칸에 256² 체크무늬(작은 단계로 그려 보라색, 단계 수가 바뀌는 칸 재사용), 필요 크기로 읽은 크기·단계마다 handle·놓은 뒤 남은 그림, 키우며 앞 handle을 놓는 흐름과 전체 크기 뒤 썸네일(스트레스 뒤에도 칸 유지), 짧은 변이 단계인 파일은 텍스처 하나(파일을 지운 뒤에도 등록), 읽은 쪽을 놓은 뒤 빌린 칸이 자기 읽기 단계를 맡음, 1/8로 읽은 투명 가장자리 색(바로 읽기 = 읽기 취소 10회 뒤의 읽기), 사슬 생성 시간(홀수 크기 포함)·등록 시간(4096²을 256으로 읽기 포함), 300장과 한 파일 6단계 등록·해제 20회 |
| `--image-readback` | 완료 프레임 RGBA 읽기와 취소 |
| `--image-files` | 프레임 PNG 저장: 세 프레임의 픽셀, 창 크기 변경 뒤 크기, 한도(`MaxPendingFrameImageFiles`)를 넘은 요청은 `Busy`, 제출되지 않은 프레임은 `Cancelled`, 장치를 일부러 없앨 때 프레임 링에 남은 프레임(없애기 전 마지막 두 프레임과 그 뒤)은 저장마다 `Cancelled`이고 파일 없음, 같은 프레임의 `ReadImage`도 실패, `Run`이 돌아올 때 모두 끝남, 임시 파일 없음 |
| `--image-file-timing <폭> <높이>` | 측정(실패 조건 아님): `ReadImage`와 `SaveImageFile` 요청이 렌더 루프를 더 붙잡는 시간 표. Release로 돌린다 |
| `--pointer-claim` | `SceneGameClient::ClaimsPointer`: 잡은 Update의 Scene은 키만(누른 채 끌어도), `OnClientUpdated`는 늘 전부. Scene이 받은 누름은 뗄 때까지 묻지 않아 Scene의 끌기가 이어지고, 뗀 뒤에는 다시 잡음. 잡은 Update의 Scene도 `cameToFront`를 받음 `inBackground`도 Scene에 그대로 간다 |
| `--draw-statistics` | 성능 표본의 프레임당 draw 수 |
| `--heap-binds` | 이미지·글자를 번갈아 그려도 프레임당 `SetDescriptorHeaps` 한 번 |
| `--render-rate` | 실행 중 렌더 속도 모드 전환(1배·2배·무제한) |
| `--scene-manager` | 지연 전환, 보존 정책, 종료 순서 |
| `--engine-contracts` | 엔진 계약 위반 9가지(빈 `FixedWindowSize`, 두 번째 `BackgroundWorkObservation`·`CrashDumpService`·`ThrownExceptionWatch`, 초기화 전 `SceneManager` 등록·시작, 등록 안 된 첫 Scene, null을 돌려준 Scene 팩토리, 다른 COM 모델에 들어간 스레드의 `ComApartment`). [계약 위반 시험](#계약-위반-시험) |
| `--window-control` | 창 크기·모드·위치(끌기가 끝난 자리), 해상도 조회, 포인터 모양, 세션 종료 알림(`WM_ENDSESSION`을 창에 보냄: TRUE·FALSE·두 번·main loop 밖) |
| `--audio-clock` | 기본 출력의 clock 스냅샷 흔들림 |
| `--headless-error` | 숨김 실행에서 Update 예외 뒤의 정리와 비차단 종료. 첫 Scene 시작이 실패하면 그 Scene과 `SceneGameClient`가 정리된 뒤 `Run`이 보고 |
| `--device-loss` | 시작 기록, 일부러 제거한 장치(그림 칸을 쓰고 놓는 중인 실행, 제거 뒤 `Present` 전에 픽셀·파일 그림을 올리는 실행 포함)의 보고서와 순서(보고서 → Client `Shutdown` → 치명적 오류), DRED 켬·끔, Aftermath 없음 기록. 그림을 올리는 실행은 디버그 레이어를 끄고·켜고 하며, 켠 것은 프로세스 전체라 마지막에 실행 |
| `--graphics-options` | 그래픽 장치 시험 설정 전부. 검증 레이어는 프로세스 전체라 마지막에 실행. 디버그 레이어 없는 PC는 건너뜀을 출력 |
| `--main-loop-watch` | 멈춘 Update는 멈춤·풀림 한 번씩, 창 메시지 루프는 알리지 않음 |
| `--background-work` | `BackgroundWork` 목록·알림·결과, 표 한도 |
| `--thrown-exceptions` | `ThrownExceptionWatch` 계수·기록 |
| `--crash-dump` | 자식 프로세스를 여섯 방법으로 죽여 덤프·통지 확인(noexcept 함수 안의 메모리 부족 → `std::terminate` 포함), 보관 한도, 크래시 원인 글(덤프 comment·통지, 처음 글만), 검사하는 구성(Debug·QA)의 빌림 위반 원인. 임시 폴더 사용 |
| `--pcm-blocks [경로]` | 칸으로 나눠 푼 PCM이 통째로 푼 것과 샘플까지 같은지, 이동·멈춤·해제, `BackgroundRelease::WaitUntilIdle`이 넘긴 값이 모두 없어진 뒤 돌아옴(200회), 둘째 칸에서 디코딩이 멈추는 가짜 reader(실패 이유·`bad_alloc`)로 `Current`가 이유를 주고 더 읽히지 않음 |
| `--block-playback [경로]` | 칸 단위 실제 재생이 원본과 샘플까지 같은지, 2배속. 로딩이 멈춘 음원(깨진 데이터, 메모리 부족)이 첫 칸에서·옮겨 가기를 기다리는 동안·재생 중에 이유를 알리고 `Loading`에 머물지 않는지. 3분쯤 |
| `--sample-channels` | 샘플 voice의 다시 시작: 소리 끝 ±8 ms를 0.25 ms씩 훑어 아직 재생 중일 때 다시 시작하면 모두 울림(채널을 되감으면 빠짐), 1~6번 시작에 울리는 채널 1·2·2·2·2·2(세 번째부터 가장 오래된 칸을 멈춤), 멈춤·일시정지·음량·피치가 앞 채널에도 닿음, 다시 시작의 피치·버스는 새 채널에만, 일시정지된 voice의 다시 시작은 멈춘 앞 꼬리를 남기지 않음, 위치를 지정한 일시정지 다시 시작은 새 채널만 붙잡음, 거절된 다시 시작은 아무것도 시작하지 않고 앞 꼬리를 그대로 둠, manager의 ID 하나와 앞 꼬리의 bus 보관, 스트림은 채널 하나, 다시 시작 3,000회 뒤 채널 2개, 한 블록 안의 1,000회는 믹서의 voice 수를 넘으면 이유와 함께 거절되고 울리던 소리는 그대로이며 다음 블록부터 다시 됨. NoSound 출력이라 소리가 나지 않음 |
| `--audio-pcm [경로]` | PCM 디코딩·속도 변환, 반복 디코드, 속도 변환한 재생과 자리 옮기기, 비동기 Clip 로딩 취소(던진 예외 0개), 깨진 데이터(잘린 머리, ID3 크기, Ogg·MP3·Media Foundation 오류)와 PCM 없는 WAV가 디코더·seek reader·블록 스트림·Clip 모드마다 이유로 끝남(던진 예외 0개), `ReleaseRetiredClips` 뒤 바로 파일 이동·삭제(블록 재생·디코딩 중 Clip, 25회) |
| `--offscreen-frames` | 창 밖의 프레임이 같은 크기의 창과 픽셀까지 같은지(겹친 Canvas, 반투명, 글자), 창 프레임 사이에 다른 크기로 400장, `Finish`가 모든 그림을 완료. 그림의 readback 버퍼: 늦게 읽는 스레드와 오래 쥔 그림을 두고 3000장(크기 변경 포함)에서 그림이 바뀌지 않고 버퍼를 다시 씀, 버퍼의 그림으로 쓴 영상이 `ReadImage` 복사본으로 쓴 영상과 같음(섞은 프레임, 48장에 쓰는 그림), 쉬는 버퍼의 한도, 취소·놓기·실패한 파일 30번 뒤 남는 버퍼 없음, 장치를 잃은 뒤에도 쥔 그림을 읽음 |
| `--mixer-backend [폴더]` | PhantomAudio 백엔드(`Offline`): 예약한 소리가 그 샘플에서 파일 값 그대로, voice 한도와 거절, 시작·정지 5천 번, 같은 소리 다시 시작 5천 번, clip 해제와 종료 뒤의 호출, 비동기 로드·속도 변환·취소, `NoSound`가 시스템 시계의 속도로 섞음, `NoSound`에서 블록 길이를 바꾼 직후 clock snapshot이 날값(`smoothed` false)이고 뒤에 다시 추정값(stream이 바뀌면 추정기의 기록을 새로 시작), 믹서에서 막 끝난 stream voice를 update 없이 40번 다시 시작해 41번 모두 소리 남, output을 바꾸는 동안 600 ms가 흘러도 clock이 시스템 시계를 따르고 울리던 voice는 clock대로·일시정지된 voice는 제자리. 재생 순서 15개의 소리가 음원의 샘플과 믹서 규칙(시작·끝 clock, 64 프레임 ramp, 채널)으로 계산한 값과 같은지, 차이(시작 샘플, dBFS)를 줄마다 출력. 폴더를 주면 계산한 값과 결과를 raw stereo float로 남김. 살아 있는 voice 아래의 buffer 변경과 output의 자기 길이(`AudioOwnDspBufferLength`). 장치 없이 볼 수 있는 `WasapiExclusive`: 놓기·쥐기를 기억함 |
| `--mixer-streams` | PhantomAudio 백엔드의 칸 단위 clip: `Offline`에서 가장 빨리 섞어도 모든 샘플이 원본과 같음, 2배속, 아무 자리로 다시 시작 300번, 기다리는 동안 바꾼 음량·일시정지·시작 clock, 두 번째 voice, clip이 먼저 끝난 voice, 실시간으로 자리 옮기기 12번, 네 상태에서 놓은 60개의 파일을 바로 옮기고 핸들 수가 그대로. 이어서 5·15분 음원의 준비 시간·메모리·이동 시간을 측정(실패 조건 아님) |
| `--bus-effects` | bus 효과의 계약(`Offline`): 처음 값, 범위 밖의 값, 소리를 바꾸지 않는 끝, bypass와 해제 뒤 원래 소리, 없는 파라미터·효과의 거절, mute한 bus의 잔향, bus·`AudioSystem`이 먼저 끝나는 순서, 만들기·바꾸기·놓기 2,000번과 64개 한꺼번에, 필터마다 cutoff 다섯에서 음 셋의 크기가 정해진 값과 1.5 dB 안에서 같음 |
| `--mixer-device` | PhantomAudio 백엔드의 장치, 엔진의 계약으로: `Asio`는 이름과 함께 거절되고 fallback이 `NoSound`에서 끝남. 이 PC의 장치에서(작은 사인파 소리가 남): 기본 장치가 열리고 목록의 첫째, clock snapshot에 지연이 실림, 블록 길이·장치·`NoSound`·다시 장치로 바꿔도 voice가 살고 clock과 rate가 이어지며 clock이 시스템 시계의 0.8~1.2배 속도, 기록에 재생 중인 stream이 남음, 장치가 받는 buffer 길이(`DspBufferLengths`)와 장치의 자기 buffer, 고른 장치를 놓고 기본 장치로(`UseDefaultOutputDriver`). 장치가 없으면 그 부분을 건너뜀을 출력. 조종하는 장치로 하는 시험(기본 장치 따라가기, 섞는 시각, 재생 중 옮겨 감)은 PhantomAudio의 `system-devices`다 |
| `--offline-audio` | `Offline` output: `Update`마다 한 블록, 예약한 소리가 그 샘플에서 시작, 스냅샷이 섞은 길이를 셈, 다른 `AudioSystem`과 함께 실행 |
| `--video-files [경로]` | MP4를 써서 다시 읽음: 프레임 수·첫 시각 0·색·섞은 프레임, 한 프레임 섬광과 클릭의 시각 차, 홀수 크기, 취소 20번 뒤 남는 파일 없음, 있는 파일 보존, 만들 수 없는 폴더, 대기 프레임이 가득 찬 채 실패한 파일의 `TakesFrame`, 반쪽 frame 소리(계약 위반), 창 크기별 속도. 경로를 주면 확인한 영상을 남김 |

GPU를 쓰는 검사는 GPU 오류·손상 진단의 수집 성공·불가·실패를 구분한다. 수집 불가는 오류 없음이 아니다.

## 병합 전 검증

`Scripts/Verify/VerifyEngine.ps1`이 엔진 PR의 병합 전 검증 전부를 차례로 돌리고 끝에 결과 표를 적는다. 하나라도 실패하면 종료 코드 1이다.
로그와 결과 표(`engine-summary.txt`)는 `build/verify/`다.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/Verify/VerifyEngine.ps1
```

| 단계 | 내용 |
| --- | --- |
| 빌드 | `PhantomCore.sln` Debug·Release·QA를 Code Analysis와 함께 다시 빌드(`-Target Build`면 증분). 오류·경고 줄이 하나라도 있으면 실패 |
| 생성 파일 | [생성 헤더 검사](#생성-헤더-검사), 빌드 뒤 `Engine/Graphics.D3D12/Shader/Generated`가 커밋한 것과 같은지 |
| 장치 옵션 목록 | 스크립트가 돌리는 옵션과 돌리지 않는 옵션(자식 프로세스용, 인자가 필요한 것, 측정)을 합친 목록이 `Tests/RuntimeTestsMain.cpp`의 옵션과 같은지 |
| CPU 테스트 | Debug·Release·QA |
| 장치 테스트 | Debug·Release는 인자 없이 한 번과 [장치 옵션](#장치-통합-테스트)마다 한 번(`--texture-assets`, `--image-file-timing` 제외). QA는 인자 없이와 `--crash-dump` |
| 스타일 | `check_style.py --self-test`, `check_style.py` |

- **공유 잠금**: 처음부터 끝까지 Engine 잠금(`VerifyLock.ps1`)을 쥔다. 엔진을 쓰는 Client 검증 스크립트도 서브모듈의 이 도우미로
  같은 잠금을 쓴다. 잠금 폴더는 `PHANTOMCORE_VERIFY_LOCKS`, 없으면 작업 폴더(저장소 주 체크아웃들을 담은 폴더)의 `verify-locks`다.
  Engine은 배타 잠금, Build는 다른 산출물을 건드리지 않는 코드 분석용 공유 잠금이다. 먼저 받은 번호표가 먼저 잡는다.
- **테스트 음량**: 이 저장소 아래 exe의 앱별 볼륨만 10%로 줄인다(`TestAudioVolume.ps1`, Windows 전체 볼륨은 그대로).
- **CPU**: 스크립트와 그 자식을 논리 코어 절반(affinity `0x43FC`)·BelowNormal로 돌리고 `cl /MP4`, `msbuild /m:4 /nodeReuse:false`를 쓴다.
  `-FullCpu`는 사용자가 PC를 비워 둔 때만 쓴다.
- **사용자 프로그램**: 바탕화면 `youmu-demo`나 EternalReturn이 떠 있으면 잠금을 잡기 전과 장치 테스트마다 끝날 때까지 기다린다.
- **빌드 재시도**: 손상된 obj·pdb(LNK1103, LNK4209, LNK1236)로 실패하면 그 구성의 중간 파일 폴더를 지우고 한 번만 다시 빌드한다
  (`BuildRetry.ps1`). 첫 로그는 `.log.first`로 남는다. 다시 실패하면 중간 파일을 지우지 않고 남긴다.
- `-SkipDevice`는 장치 테스트를 건너뛴다. 창·GPU를 쓸 수 없을 때만 쓰고, 병합 전 검증으로는 부족하다.
- 장치 옵션을 더하거나 지우면 `VerifyEngine.ps1`의 목록과 위 [표](#장치-통합-테스트)를 함께 고친다.

## 계약 위반 시험

`FailContract`로 끝나야 하는 전제 위반은 사례 표(`ContractCase`, `Tests/App/ContractCases.h`) 하나로 둔다. 사례마다 시험 실행 파일이 자기 자신을
`--contract <사례>` 자식 프로세스로 다시 띄워 종료 코드 3과 `contract failed: <전제> at <파일>(<줄>) in <함수>` 보고를 확인하고, 이어서 사례를
가리키지 않는 자식이 종료 코드 0·보고 없음으로 끝나는지 본다. `--contract`는 직접 돌리는 옵션이 아니다. 새 전제는 그 영역의 표에 사례만 더한다.
실행 파일마다 `ContractTables()`(main 파일)가 자기가 돌릴 표를 모은다.

| 표(`Tests/`) | 사례 | 도는 곳 |
| --- | --- | --- |
| `App/ContractFailureTests` | 계약 위반 장치 자체(깨진 전제 하나, 보고가 자기 자리를 가리킴) | CPU |
| `Collision/CoreContractTests` | Core System·Visual2D·Geometry 52(Camera·MeshInstance·TransformNode·화면 관리자·Canvas·노드·컴포넌트·표면·Shape). MeshInstance 4개는 SDK 라이브러리가 필요해 CPU에서는 뺀 48 | CPU, 장치 인자 없음 |
| `App/EngineContractTests` | App·Platform·Scene 8 | 장치 `--engine-contracts` |
| `App/GraphicsContractTests`(`TextureLifetimeTests`·`TextBoundaryTests`의 사례 포함) | 프레임 이미지 2, texture 2, text 18, 영상 파일 2 | 장치: 이미지·texture·text·`--video-files` 옵션이 사례마다 `BreaksContract` |
| `Audio/AudioContractTests` | consumer 없는 디코딩 1, 속도 변환 인자(채널 수·온전하지 않은 frame·rate) 3 | 장치 인자 없음 |

## 글자 스트레스

`PhantomCore.StressClient --kind text-*`. 글자 그리기(`Engine/Graphics.D3D12/Text`)나 그것이 쓰는 Descriptor 힙·프레임 자원을
바꿨을 때만 돌린다.

| 종류 | 하는 일 | 볼 것(`engine.log`) |
| --- | --- | --- |
| `text-pages --peak N` | 큰 글리프를 N글자까지 늘려 아틀라스를 한도까지 채우고 비우기를 되풀이 | 장 수가 16장으로 돌아오는지, `blocks`, `vram` |
| `text-mass --peak N` | 한 프레임의 글자를 N개까지 두 배씩 늘리고 비우기를 되풀이 | `longest`, `private` |
| `text-blink` | 글자 화면 전체를 프레임마다 보이기·숨기기 | `private`·`handles`·`vram`이 늘지 않는지, `raster` 0 |
| `text-churn` | 프레임마다 글자 400개를 다른 글자·크기·굵기로 교체 | `private`·`handles`·`vram`이 늘지 않는지 |

- 2초마다 기준 글자의 화면 픽셀을 처음과 비교한다. 종료 코드: 정상 0, 장치 손실 2, 픽셀 다름·오류 3.
- `--out` 폴더에 `engine.log`(1초마다의 값), `result.txt`, 장치 손실 때 `loss.txt`. `--hidden`은 창을 띄우지 않는다.
- 다른 `--kind`와 옵션은 `Tests/Stress/StressClientMain.cpp` 머리 주석에 있다.

```powershell
bin\x64\Release\PhantomCore.StressClient.exe --out build\stress\pages --kind text-pages --peak 3500 --seconds 120 --hidden
```

`text-mass`는 `--peak 4000000 --seconds 90`, `text-blink`는 `--rate unlimited`를 붙여 같은 방식으로 돌린다.

## 스타일 검사

`Scripts/Verify/check_style.py`는 코드 구조 원칙(`AGENTS.md`의 소스 규칙) 위반 가운데 기계적으로 찾을 수 있는 것을 센다.
Client 저장소와 같은 스크립트다. 규칙 이름과 뜻은 스크립트 머리 주석에 있다.

- 범위(`style-config.json`): `Engine/`. `/ThirdParty/`, `/Shader/Generated/`, 생성 `PhantomCore.h`는 제외.
- 세는 것: 싱글턴·함수 안 가변 `static`·전역 가변 상태, 이유 주석 없는 `shared_ptr`·raw pointer 멤버, `new`·`.release()`,
  `throw`·`catch`, `mutable` 멤버, `const_cast`, bool+out 오류 인자, `-1` sentinel 기본값, `switch`.
- 위반이 하나라도 있으면 실패한다. 기준치는 없다.
- 위반은 고친다. 고칠 수 없는 자리만 그 줄이나 바로 윗줄에 `// style-allow(규칙): 이유`를 단다.
  새 규칙을 넣는 PR은 기존 위반을 그 PR에서 고친다(Client `Docs/Contributing/Verification.md`의 "스타일 검사").
- `style-config.json`의 `strict`에 든 규칙은 이유 주석이 있어도 센다. 엔진은 `reference-member`만 넣는다(raw pointer 멤버는 이유 주석으로 둔다).
  멤버 포인터(`T C::*`)는 raw pointer 멤버로 세지 않는다.
- `reference-member`(참조 멤버와, 이름이 `_`로 끝나는 `span`·`string_view`·`reference_wrapper` 멤버)는 `strict`에 든 저장소에서만 센다.
  호출보다 오래 남는 빌림은 [`Borrowed<T>`](BorrowedPointers.md)로 두고, 호출 하나나 스택의 guard, `BorrowAnchor`를 달 수 없는 타입(COM, 표준 타입),
  고정 글자, 자기 메모리를 보는 view만 `style-allow(reference-member)`에 실제 수명을 적는다.
- 허용 조건(Client `Docs/Contributing/Verification.md`의 "스타일 검사"와 같다): `enum-switch`는 이유가 `small`·`simple`·`closed`로,
  `mutable`은 `counter`(감시 카운터)나 `lazy`(dirty 플래그로 무효화하고 const get에서 다시 계산하는 캐시)로 시작하는
  `style-allow`만 받는다(`allow-reasons`). `global-mutable`은 감시 모듈 `CrashDump.cpp`·
  `ThrownExceptionWatch.cpp`·`BackgroundWork.cpp` 안에서만 받는다(`allow-only`).

```powershell
python Scripts/Verify/check_style.py --changed      # PR 전: origin/main과 다른 파일과 새 파일만
python Scripts/Verify/check_style.py                # 전체(CPU CI와 Client VerifyAll이 돌림)
python Scripts/Verify/check_style.py --list [규칙]  # 지금 잡히는 자리
python Scripts/Verify/check_style.py --self-test    # 규칙마다 일부러 넣은 위반을 잡는지
```

## 생성 헤더 검사

커밋된 `Engine/SDK/PhantomCore.h`가 지금의 기능 헤더로 만든 결과와 같은지 본다. CPU CI가 돌린다.
다르면 `Engine/SDK/PhantomCore.vcxproj`를 빌드해 다시 만든 헤더를 커밋한다. 줄 끝은 비교하지 않는다.

```powershell
powershell -NoProfile -File Scripts/Verify/CheckGeneratedHeader.ps1
```

못 잡아 리뷰에서 보는 것: 참조 순환, `new` 밖의 동적 할당, `switch`가 enum으로 가르는지, 괄호로 초기화한 전역(`T g(1);`),
참조·`span`·`string_view` 멤버의 수명 근거, 이유 주석의 내용, `const` 기본(clang-tidy `misc-const-correctness`).

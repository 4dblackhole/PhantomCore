# PhantomCore 통합 가이드

새 게임은 엔진 소스의 폴더 구조를 몰라도 `PhantomCore.h`와 `PhantomCore.lib`만으로 엔진 API를 쓴다.

## 같은 솔루션에서 사용하는 방법

1. `Engine/SDK/PhantomCore.vcxproj`를 프로젝트 참조로 추가한다.
2. **C/C++ > 일반 > 추가 포함 디렉터리**에 `Engine/SDK`를 추가한다.
3. Client 소스는 `#include "PhantomCore.h"` 하나만 쓴다. 기능별 원본 헤더나 FMOD·D3D12 구현 헤더를 include하지 않는다.

- `PhantomCore.h`의 자동 링크 지시문이 `PhantomCore.lib`, D3D12·DXGI·WIC·DirectWrite, FMOD import library를 연결한다.
  끄려면 `PHANTOMCORE_NO_AUTOLINK`를 정의하고 직접 링크한다.
- FMOD import library를 찾도록 `Directory.Build.props`의 `FmodRoot` 탐색 설정을 유지한다.

## 빌드 산출물만 전달하는 방법

같은 구성의 `PhantomCore.h`와 `PhantomCore.lib`를 준다. 소비 프로젝트는 헤더 폴더를 추가 포함 디렉터리에,
lib 폴더와 FMOD x64 import library 폴더를 추가 라이브러리 디렉터리에 넣는다.

| 구성 | FMOD | CRT |
| --- | --- | --- |
| Debug | `fmodL_vc.lib` / `fmodL.dll` | `/MDd` |
| Release | `fmod_vc.lib` / `fmod.dll` | `/MT`(정적) |
| QA | `fmod_vc.lib` / `fmod.dll` | `/MT`(정적), `PHANTOMCORE_CHECK_BORROWS=1` |

엔진과 소비 프로젝트의 구성·CRT를 맞춘다(섞으면 LNK2038). `Directory.Build.props`가 Release·QA 엔진 전체에 `/MT`를 지정하므로
그 결과물은 Visual C++ 재배포 패키지가 필요 없다. QA는 [빌림 검사](BorrowedPointers.md#검사-구성)를 켠 Release이고,
소비 프로젝트도 같은 정의를 해야 한다(다르면 `detect_mismatch`로 링크 실패).

Release·QA의 lib는 `/GL`로 만든다. 소비 프로젝트는 `/LTCG`로 링크하고, Visual Studio의 기본값인 `/LTCG:incremental`은 쓰지 않는다
(이유와 설정 예: 엔진의 `Directory.Build.targets`).

개발용 화면 표시(`PHANTOMCORE_DEVELOPMENT_DISPLAY`): 엔진이 그리지 못한 것의 자리에 개발자·테스터가 볼 표시를 그린다
([월드 평면 Canvas](Visual2DArchitecture.md#월드-평면-canvas)의 `NO SLOT`). `Directory.Build.props` 한 곳이 Debug·QA에만
정의하고, Release에는 표시도 그 텍스처·descriptor도 없다. 엔진 내부에서만 쓰며 타입을 바꾸지 않으므로 소비 프로젝트는
정의하지 않는다.

## 런타임에 별도로 필요한 파일

- FMOD 런타임 DLL과 FMOD 라이선스·표기 요건에 따른 문서
- Client의 게임 asset, 글꼴과 그 글꼴의 라이선스 문서

공통 D3D12 셰이더는 `PhantomCore.lib`에 내장된다. 엔진 HLSL 파일은 배포하지 않는다.

## 이름 표기

- 공개 이름은 `PhantomCore` 네임스페이스에 있다. 헤더에서는 `PhantomCore::IGameClient`처럼 한정한다. 전역 별칭은 없다.
- 구현 파일은 모든 include 뒤에 `using namespace PhantomCore;`를 둘 수 있다. 헤더에는 두지 않는다.
- 이미지 파일은 `Visual2DRenderSystem::LoadImageFile`로 읽는다(Win32 `LoadImage` 매크로와 충돌하지 않아 `#undef`가 필요 없다).

## 최소 Client 예시

```cpp
#include "PhantomCore.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    return PhantomCore::Run(std::make_unique<MyGameClient>());
}
```

`MyGameClient`는 `IGameClient`를 구현하거나 `SceneGameClient`를 상속해 Scene을 등록한다([EngineOverview](EngineOverview.md)).

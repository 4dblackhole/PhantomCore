[CmdletBinding()]
param([ValidateSet('Build', 'Rebuild')][string]$Target = 'Rebuild', [switch]$SkipDevice, [switch]$FullCpu)
# 엔진 병합 전 검증(Docs/Testing.md "병합 전 검증"). 모든 단계를 돌리고 끝에 결과 표를 적습니다. 하나라도 실패하면 exit 1.
#   1. PhantomCore.sln Debug·Release·QA 빌드 + MSVC Code Analysis(기본 Rebuild)
#   2. 생성 파일이 커밋한 것과 같은지: PhantomCore.h(CheckGeneratedHeader.ps1), 빌드가 다시 만든 내장 셰이더
#   3. 장치 옵션 목록이 Tests/RuntimeTestsMain.cpp의 옵션과 같은지
#   4. CPU 테스트 Debug·Release·QA
#   5. 장치 테스트: Debug·Release는 인자 없이 한 번 + 옵션마다 한 번, QA는 인자 없이와 --crash-dump
#   6. 스타일 검사(self-test, 기준치)
# 처음부터 끝까지 공유 Engine 잠금(VerifyLock.ps1, Client 검증과 같은 잠금)을 쥐고, 이 저장소 아래 exe의 앱 볼륨을
# 10%로 줄입니다(TestAudioVolume.ps1, Windows 전체 볼륨은 그대로).
# - CPU: 이 프로세스와 자식을 논리 코어 절반(affinity 0x43FC)·BelowNormal로 돌리고 cl /MP4, msbuild /m:4 /nodeReuse:false를 씁니다.
#   -FullCpu는 사용자가 PC를 비워 둔 때만 씁니다(제한 없음).
# - 데모(바탕화면 youmu-demo)나 EternalReturn이 떠 있으면 잠금을 잡기 전과 장치 테스트마다 끝날 때까지 기다립니다.
# - 빌드가 손상된 obj·pdb(LNK1103, LNK1236)로 실패하면 그 구성의 중간 파일 폴더를 지우고 한 번만 다시 빌드합니다.
# - -SkipDevice는 장치 테스트(5)를 건너뜁니다(창·GPU를 쓸 수 없을 때. 병합 전 검증으로는 부족).
# 로그: build/verify/
$ErrorActionPreference = 'Stop'
$engineRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$logDir = Join-Path $engineRoot 'build\verify'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
Set-Location $engineRoot

$buildConfigurations = @('Debug', 'Release', 'QA')
# 장치 옵션. 직접 돌리지 않는 옵션(자식 프로세스용, 인자가 필요한 것, 측정)은 $deviceOptionsNotRun에 두고 3단계가 둘을 합친 목록을 코드와 맞춥니다.
$deviceOptions = @('--input-state', '--texture-lifetime', '--text-rendering', '--text-boundaries', '--text-caret', '--text-pixels',
    '--window-width', '--visual2d-pixels', '--pixel-images', '--canvas-images', '--file-images', '--image-readback', '--draw-statistics',
    '--heap-binds', '--render-rate', '--scene-manager', '--window-control', '--audio-clock', '--headless-error',
    '--device-loss', '--main-loop-watch', '--background-work', '--thrown-exceptions', '--crash-dump', '--pcm-blocks',
    '--block-playback', '--audio-pcm', '--graphics-options', '--image-mipmaps', '--image-leases', '--image-files',
    '--pointer-claim', '--sample-channels', '--engine-contracts', '--offscreen-frames', '--offline-audio', '--mixer-backend', '--bus-effects', '--mixer-streams', '--mixer-device', '--video-files')
$deviceOptionsNotRun = @('--contract', '--crash-dump-child', '--texture-assets', '--image-file-timing')
$qaDeviceOptions = @('', '--crash-dump')

if (-not $FullCpu) {
    $self = [Diagnostics.Process]::GetCurrentProcess()
    $self.ProcessorAffinity = [IntPtr]0x43FC
    $self.PriorityClass = 'BelowNormal'
    $env:_CL_ = '/MP4'
}
$env:MSBUILDDISABLENODEREUSE = '1'
$msbuildNodes = if ($FullCpu) { '/m' } else { '/m:4' }

$results = New-Object System.Collections.Generic.List[string]
function Write-Step([string]$Text) { Write-Host "[$(Get-Date -Format HH:mm:ss)] $Text" }
function Add-Result([string]$Name, [bool]$Passed, [string]$Detail = '') {
    $state = if ($Passed) { 'PASS' } else { 'FAIL' }
    $line = "$state $Name"
    if ($Detail) { $line += " ($Detail)" }
    $results.Add($line)
    Write-Step $line
}
# 사용자가 데모나 EternalReturn을 하는 동안 창·GPU·소리 시험을 하지 않습니다.
function Wait-UserApps {
    $notice = [datetime]::MinValue
    while (Get-Process -ErrorAction SilentlyContinue | Where-Object { ($_.Path -like '*\Desktop\youmu-demo\*') -or ($_.ProcessName -like 'EternalReturn*') }) {
        if (((Get-Date) - $notice).TotalMinutes -ge 5) { Write-Step 'waiting: the demo or EternalReturn is running'; $notice = Get-Date }
        Start-Sleep -Seconds 30
    }
}

# Visual Studio 개발자 환경
if (-not ((Get-Command cl -ErrorAction SilentlyContinue) -and (Get-Command msbuild -ErrorAction SilentlyContinue))) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $install = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $install) { throw 'C++ 도구가 있는 Visual Studio를 찾지 못했습니다.' }
    $env:Path = "$(Split-Path -Parent $vswhere);$env:Path"
    Import-Module (Join-Path $install 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $install -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    Set-Location $engineRoot
}
if (-not $env:FMOD_ROOT) {
    $defaultFmod = 'C:\Program Files (x86)\FMOD SoundSystem\FMOD Studio API Windows'
    if (Test-Path -LiteralPath (Join-Path $defaultFmod 'api\core\inc\fmod.hpp')) { $env:FMOD_ROOT = $defaultFmod }
}

$script:RepoRoot = $engineRoot
. (Join-Path $PSScriptRoot 'VerifyLock.ps1')
. (Join-Path $PSScriptRoot 'BuildRetry.ps1')

# 명령의 stdout과 stderr를 한 로그에 글자로 적고 종료 코드를 돌려줍니다.
# - 프로그램이 stderr에 쓰면 PowerShell 5.1이 그 줄을 오류 레코드로 만듭니다. 'Stop'이면 스크립트 전체가 거기서 끝나므로
#   이 함수 안에서만 'Continue'로 두고 레코드를 글자로 바꿉니다. 결과는 종료 코드로만 판단합니다.
# - 명령이 PowerShell 스크립트이고 예외로 끝나면 그 글을 로그에 더하고 1을 돌려줍니다.
function Invoke-Logged([scriptblock]$Command, [string]$Log) {
    $ErrorActionPreference = 'Continue'
    $global:LASTEXITCODE = 0
    try {
        & $Command 2>&1 | ForEach-Object { "$_" } | Out-File -LiteralPath $Log
        return $LASTEXITCODE
    }
    catch {
        "$_" | Out-File -LiteralPath $Log -Append
        return 1
    }
}

function Invoke-EngineBuild([string]$Configuration) {
    $log = Join-Path $logDir "engine-build-$Configuration.log"
    $build = { Invoke-Logged { msbuild PhantomCore.sln $msbuildNodes /nodeReuse:false /nologo /v:m /t:$Target /p:Configuration=$Configuration /p:Platform=x64 /p:RunCodeAnalysis=true } $log }
    $code = & $build
    if (Test-CorruptIntermediates $log) {
        Write-Step "corrupt intermediates (LNK1103/LNK1236) in $Configuration -> removing them and retrying once"
        Copy-Item -LiteralPath $log -Destination "$log.first" -Force
        $configurations = Get-SolutionProjectConfigurations -Solution (Join-Path $engineRoot 'PhantomCore.sln') -Configuration $Configuration
        Get-IntermediateDirs -Roots @(Join-Path $engineRoot 'build\obj') -Configurations $configurations |
            ForEach-Object { Write-Step "  remove $_"; Remove-Item -LiteralPath $_ -Recurse -Force }
        $code = & $build
    }
    # msbuild가 0을 내도 로그에 오류 줄이 있으면 실패입니다.
    $errors = @(Select-String -LiteralPath $log -Pattern ': (fatal )?error [A-Za-z]+\d+' | Select-Object -First 20)
    $warnings = @(Select-String -LiteralPath $log -Pattern ': warning [A-Za-z]+\d+' | Select-Object -First 20)
    $errors + $warnings | ForEach-Object { Write-Host "  $($_.Line)" }
    # 새 진단은 실패입니다(AGENTS.md 검증). 분석 경고도 여기서 실패로 셉니다.
    Add-Result "build $Configuration" (($code -eq 0) -and ($errors.Count -eq 0) -and ($warnings.Count -eq 0)) "log: $log"
}

function Test-GeneratedFiles {
    # PhantomCore.h는 CPU CI와 같은 검사(CheckGeneratedHeader.ps1)로 봅니다.
    $headerLog = Join-Path $logDir 'engine-generated-header.log'
    $headerPassed = (Invoke-Logged { & (Join-Path $PSScriptRoot 'CheckGeneratedHeader.ps1') } $headerLog) -eq 0
    Add-Result 'generated PhantomCore.h' $headerPassed $(if (-not $headerPassed) { "log: $headerLog" } else { '' })
    # 내장 셰이더는 빌드가 다시 만듭니다. 빌드 뒤 커밋한 것과 달라졌으면 다시 만든 파일을 커밋하지 않은 것입니다.
    $changed = @(& git -C $engineRoot status --porcelain -- 'Engine/Graphics.D3D12/Shader/Generated')
    $changed | ForEach-Object { Write-Host "  $_" }
    Add-Result 'generated shaders' ($changed.Count -eq 0) $(if ($changed.Count) { 'commit the regenerated shaders' } else { '' })
}

function Test-DeviceOptionList {
    $source = Get-Content -Raw -LiteralPath (Join-Path $engineRoot 'Tests\RuntimeTestsMain.cpp')
    $inCode = @([regex]::Matches($source, 'argv\[1\]\)\s*==\s*"(--[a-z0-9-]+)"') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $known = @($deviceOptions + $deviceOptionsNotRun | Sort-Object -Unique)
    $missing = @($inCode | Where-Object { $known -notcontains $_ })
    $stale = @($known | Where-Object { $inCode -notcontains $_ })
    $detail = @()
    if ($missing.Count) { $detail += "not in VerifyEngine.ps1: $($missing -join ', ')" }
    if ($stale.Count) { $detail += "not in RuntimeTestsMain.cpp: $($stale -join ', ')" }
    Add-Result 'device option list' (($missing.Count + $stale.Count) -eq 0) ($detail -join '; ')
}

function Invoke-Test([string]$Name, [string]$Exe, [string]$Option, [string]$Log) {
    if (-not (Test-Path -LiteralPath $Exe)) { Add-Result $Name $false "missing $Exe"; return }
    $arguments = @(if ($Option) { $Option })
    $code = Invoke-Logged { & $Exe @arguments } $Log
    Add-Result $Name ($code -eq 0) $(if ($code -ne 0) { "exit $code, log: $Log" } else { '' })
}

function Start-TestAudioVolume {
    $log = Join-Path $logDir 'test-audio-volume.log'
    Remove-Item -LiteralPath $log -Force -ErrorAction SilentlyContinue
    $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$(Join-Path $PSScriptRoot 'TestAudioVolume.ps1')`"",
        '-Root', "`"$engineRoot`"", '-Level', '0.1', '-OwnerProcessId', $PID, '-Log', "`"$log`"")
    $watch = Start-Process -FilePath powershell -ArgumentList $arguments -WindowStyle Hidden -PassThru
    $deadline = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $deadline -and -not $watch.HasExited) {
        if ((Test-Path -LiteralPath $log) -and (Select-String -LiteralPath $log -Pattern 'watching' -Quiet)) { break }
        Start-Sleep -Milliseconds 100
    }
    if ($watch.HasExited) { throw "테스트 음량 감시가 시작하자마자 끝났습니다(log: $log)." }
    Write-Step "test app volume: 10% while testing (log: $log)"
    return $watch
}

Wait-UserApps
Write-Step 'waiting for the shared Engine lock'
$lock = $null
$audioWatch = $null
try {
    $lock = Enter-VerifyLock -Kind Engine -Owner ((Get-VerifyOwner) + '-engine')
    Write-Step "lock: $lock"
    $audioWatch = Start-TestAudioVolume

    foreach ($configuration in $buildConfigurations) { Invoke-EngineBuild $configuration }
    Test-GeneratedFiles
    Test-DeviceOptionList
    foreach ($configuration in $buildConfigurations) {
        Invoke-Test "cpu tests $configuration" ".\bin\CpuTests\x64\$configuration\PhantomCore.Cpu.Tests.exe" '' (Join-Path $logDir "engine-cpu-$configuration.log")
    }
    if (-not $SkipDevice) {
        $runs = @()
        foreach ($configuration in 'Debug', 'Release') { $runs += @('') + $deviceOptions | ForEach-Object { , @($configuration, $_) } }
        $runs += $qaDeviceOptions | ForEach-Object { , @('QA', $_) }
        foreach ($run in $runs) {
            Wait-UserApps
            $configuration, $option = $run
            $label = if ($option) { $option } else { '(no option)' }
            $logName = if ($option) { $option.TrimStart('-') } else { 'default' }
            Invoke-Test "device $configuration $label" ".\bin\x64\$configuration\PhantomCore.Collision.Tests.exe" $option (Join-Path $logDir "engine-device-$configuration-$logName.log")
        }
    }
    $selfTest = Invoke-Logged { python (Join-Path $PSScriptRoot 'check_style.py') --self-test } (Join-Path $logDir 'engine-style-self-test.log')
    Add-Result 'style self-test' ($selfTest -eq 0)
    $style = Invoke-Logged { python (Join-Path $PSScriptRoot 'check_style.py') } (Join-Path $logDir 'engine-style.log')
    Add-Result 'style' ($style -eq 0) $(if ($style -ne 0) { "log: $logDir\engine-style.log" } else { '' })
}
finally {
    if ($null -ne $audioWatch -and -not $audioWatch.HasExited) { Stop-Process -Id $audioWatch.Id -Force -ErrorAction SilentlyContinue }
    if ($null -ne $lock) { Exit-VerifyLock $lock; Write-Step 'released the Engine lock' }
}

$failed = @($results | Where-Object { $_ -like 'FAIL*' })
$summary = Join-Path $logDir 'engine-summary.txt'
$results | Set-Content -Encoding utf8 $summary
Write-Host ''
Write-Host "SUMMARY: $($results.Count - $failed.Count)/$($results.Count) passed (summary: $summary)"
$failed | ForEach-Object { Write-Host $_ }
if ($failed.Count) { exit 1 }
'ENGINE VERIFY PASSED'

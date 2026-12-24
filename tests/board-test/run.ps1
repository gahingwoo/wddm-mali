# run.ps1 - tests tools/windows/board-test.ps1 without a board: the whole
# command, its supervisor and its engine as real processes, on the pretend
# board of mock.ps1. On Windows also the parts that need no Mali: event logs,
# registry, scheduled tasks, the desktop helpers, the WebGL page in Edge.
#
#   powershell -ExecutionPolicy Bypass -File tests/board-test/run.ps1 [-Only name]
#
# PowerShell 7 on Linux runs the first half. -Tools: where siegetest.exe and
# isotest.exe are; then the siege and the 10-bit test run too, on WARP.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param([string]$Only = '', [string]$Tools = '', [string]$Work = (Join-Path ([IO.Path]::GetTempPath()) "board-test-ci"))

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot; $onlyCase = $Only; $work = $Work
$source = Join-Path $here '../../tools/windows/board-test.ps1'
$shell = (Get-Process -Id $PID).Path
$windows = $env:OS -eq 'Windows_NT'
$failures = @(); $checks = 0

function Check($Ok, [string]$What) {
    $script:checks++; $Ok = [bool]$Ok      # an array of matches counts
    if ($Ok) { Write-Host "    ok    $What" } else { Write-Host "    WRONG $What"; $script:failures += "${script:case}: $What" }
}

# A new pretend board; $With replaces parts of it.
function New-Board([hashtable]$With = @{}) {
    $d = Join-Path $script:work ($script:case -replace '\W+', '-')
    if (Test-Path $d) { Remove-Item $d -Recurse -Force }
    [void](New-Item -ItemType Directory -Force "$d/clips")
    foreach ($c in 'a.264', 'b.hevc', 'c-p0.ivf', 'd.av1.ivf', 'e-main10.hevc') { [IO.File]::WriteAllText("$d/clips/$c", 'x') }
    [void](New-Item -ItemType Directory -Force "$d/clips/web")
    foreach ($c in 'web-av1.mp4', 'web-h264.mp4', 'web-hevc.mp4', 'web-vp9.webm') { [IO.File]::WriteAllText("$d/clips/web/$c", 'x') }
    foreach ($a in 'arm64', 'x64', 'x86') { [void](New-Item -ItemType Directory -Force "$d/d3d11/$a"); foreach ($t in 'cstest.exe', 'd3d11gaps.exe') { [IO.File]::WriteAllText("$d/d3d11/$a/$t", 'x') } }
    $m = [pscustomobject]@{ mali = $true; virtual = $false; width = 2560; height = 1440; hz = 60; adapter = 'mock' }
    $w = [ordered]@{ chip = 'RK3588'; device = 'ACPI\RKCP7410\0'; status = 'OK'; problem = 0; boot = 7; user = 'PC\u'; nologon = $false
        dwm = @(500); dumps = @('C:\Windows\Minidump\old.dmp 1'); record = 100; events = @(); did = @(); faults = @{}; limits = @{}; absent = @()
        trace = @{ Started = 1; GpuUp = 1; WddmVersion = 0x2000; Build = 9; TdrCount = 0; CsfResetsFull = 0; CsfMmuFaults = 0 }
        reg = @{ 'DEVKEY|G610Csg' = 3; 'DEVKEY|CsfIsolate' = 1; 'DEVKEY|UmdVideo10Bit' = 1 }; screens = @($m); score = 512; load = $false
        webgl = 'OK n=9 bad=0 fps=59.8 err=0 renderer=ANGLE (Mali-G610)'; hwmd5 = 'MD5=0123456789abcdef0123456789abcdef'; hwerr = ''
        awake = 0; supervisor = 0; engine = 0; enabletask = $false; blind = ''; nomarker = $false; realtasks = $false
        siege = $null; resetgen = 4; leaky = $false; deaf = @(); bpc = 10; tencode = 0; d11 = '' }
    foreach ($k in $With.Keys) { $w[$k] = $With[$k] }
    [IO.File]::WriteAllText("$d/world.json", (ConvertTo-Json ([pscustomobject]$w) -Depth 8))
    Copy-Item "$here/mock.ps1" $d
    Copy-Item "$here/../../tools/windows/board-test-more.ps1" $d
    $t = [IO.File]::ReadAllText($source); $at = '# Dot-sourced (tests/board-test): only the functions.'
    if (-not $t.Contains($at)) { throw 'board-test.ps1 has no place for the mock' }
    [IO.File]::WriteAllText("$d/board-test.ps1", $t.Replace($at, ". '$d/mock.ps1'`n$at"))
    $script:board = $d
}
function Get-Board { for ($i = 0; ; $i++) { try { $w = ConvertFrom-Json ([IO.File]::ReadAllText("$($script:board)/world.json")); if ($w.device) { return $w } } catch { }; if ($i -gt 100) { throw 'no world' }; Start-Sleep -Milliseconds 10 } }
function Invoke-Script([string[]]$A) {
    # To files, and waiting for this process only: with a pipe, the test
    # that goes on after -NoWait would hold it open until its own end.
    $o = "$($script:board)/out.txt"
    $q = @($A | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' '
    $p = Start-Process $shell -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$($script:board)/board-test.ps1`" $q" -PassThru -RedirectStandardOutput $o -RedirectStandardError "$o.err"
    [void]$p.Handle      # or ExitCode stays empty
    $p.WaitForExit()
    $f = New-Object IO.FileStream($o, 'Open', 'Read', 'ReadWrite, Delete')
    $script:text = (New-Object IO.StreamReader $f).ReadToEnd(); $f.Close()
    $script:code = $p.ExitCode
}
function Get-RunDir { (Get-ChildItem "$($script:board)/runs" -Directory | Sort-Object Name | Select-Object -Last 1).FullName }
function Invoke-Test([string[]]$A = @()) { Invoke-Script (@('-Out', "$($script:board)/runs") + $A) }
# What Windows does at its next start: the task's command again.
function Start-Again {
    $ErrorActionPreference = 'Continue'
    & $shell -NoProfile -ExecutionPolicy Bypass -File "$(Get-RunDir)/board-test.ps1" -Supervise -Run (Get-RunDir) 2>&1 | Out-Null
}
function Get-Result { $f = "$(Get-RunDir)/result.json"; if (Test-Path $f) { ConvertFrom-Json ([IO.File]::ReadAllText($f)) } else { throw "no result.json. $($script:text)" } }
function Get-Step($r, [string]$n) { @($r.steps | Where-Object { $_.name -eq $n })[0] }
function Show($r) { foreach ($s in $r.steps) { Write-Host ('          {0,-5} {1,-13} {2}' -f $s.status, $s.name, $s.detail) } }

function Test-Case([string]$Name, [scriptblock]$Body) {
    if ($onlyCase -and $Name -notlike "*$onlyCase*") { return }
    $script:case = $Name; Write-Host "== $Name"
    $w = [Diagnostics.Stopwatch]::StartNew()
    try { & $Body } catch { Write-Host "    WRONG $($_.Exception.Message)`n$($_.ScriptStackTrace)"; $script:failures += "${Name}: $($_.Exception.Message)" }
    Write-Host "    $([int]$w.Elapsed.TotalSeconds) s"
}

# ---------------------------------------------------------------- whole runs

Test-Case 'quick run, all well' {
    New-Board
    Invoke-Test '-AllowBlackScreen'
    $r = Get-Result; Show $r
    Check ($code -eq 0 -and $r.result -eq 'PASS') "exit code 0 and PASS (got $code, $($r.result))"
    Check (-not @($r.steps | Where-Object status -ne 'PASS').Count) 'every step passed'
    Check ((@($r.steps).name -join ' ') -eq 'adapter desktop pacing furmark webgl decode-h264 decode-hevc decode-vp9 decode-av1 decode-10bit restart settings logs') 'the steps of quick mode'
    Check ($r.wddm -eq '2.0' -and $r.driver -eq '1.2.3.4' -and $r.windows -eq '26300.1 26H2' -and @($r.settings).Count -eq 3) 'versions and settings are in the result'
    Check ($text -match 'PASS: 13 PASS, 0 FAIL, 0 SKIP') 'the last line counts'
    Check (Test-Path "$(Get-RunDir)/result.txt") 'result.txt'
    $b = Get-Board
    Check (@($b.did -eq 'adapter-off').Count -eq 2 -and $b.status -eq 'OK' -and -not $b.enabletask) 'two restarts, adapter on, safety task gone'
    Check ($b.awake -ge 1) 'the screen was kept awake'
    Invoke-Test '-Status'
    Check ($code -eq 0 -and $text -match '13 PASS') '-Status shows the same'
}

Test-Case 'dwm crash at every driver stop' {
    New-Board @{ faults = @{ 'adapter-off' = 'dwmcrash' } }
    Invoke-Test '-AllowBlackScreen'
    $r = Get-Result; Show $r; $s = Get-Step $r 'restart'
    Check ($code -eq 1) "exit code 1 (got $code)"
    Check ($s.status -eq 'FAIL' -and $s.detail -match 'dwm\.exe crashed in d3d10umd\.dll \(0xc0000005\)') 'restart fails and names dwm.exe and the module'
    Check (@($s.findings | Where-Object kind -eq 'dwm').Count -eq 2) 'the new process id is seen on its own, each time'
    Check ((Get-Step $r 'logs').status -eq 'FAIL') 'the logs step fails too'
}

Test-Case 'dwm crash seen without any log entry' {
    New-Board @{ faults = @{ 'desk:webgl#1' = 'dwmcrash' }; blind = 'Application' }
    Invoke-Test
    $r = Get-Result; Show $r
    Check ((Get-Step $r 'webgl').status -eq 'FAIL' -and @((Get-Step $r 'webgl').findings | Where-Object kind -eq 'dwm').Count -eq 1) 'webgl fails: dwm.exe is another process'
    Check ((Get-Step $r 'logs').evidence -match 'cannot be trusted') 'an unreadable log is a finding'
}

Test-Case 'blue screen while the adapter is off, then resumed' {
    New-Board @{ faults = @{ 'adapter-off#2' = 'crash' } }
    Invoke-Test '-AllowBlackScreen'
    Check ($code -eq 3) "the command says it is not finished (got $code)"
    $b = Get-Board
    Check ($b.problem -eq 22 -and $b.enabletask) 'the adapter is off and the task that turns it on is there'
    Start-Again
    $r = Get-Result; Show $r; $s = Get-Step $r 'restart'
    Check ($s.status -eq 'FAIL' -and $s.crashed -and $s.detail -match 'round 2 of 2: turning the adapter off') 'the step and the round that crashed are named'
    Check (@($s.findings | Where-Object kind -eq 'bugcheck').Count -eq 1 -and $s.detail -match '0x1A') 'with the blue screen'
    Check ((Get-Step $r 'settings').status -eq 'PASS' -and (Get-Step $r 'logs').status -eq 'FAIL') 'the rest ran; logs fails'
    $b = Get-Board
    Check ($b.status -eq 'OK' -and -not $b.enabletask) 'the adapter is on again'
    Check (@($r.steps).Count -eq 13 -and $r.crashes -eq 1 -and $r.restarts -eq 1) 'every step has a result'
    Invoke-Test '-Status'; Check ($code -eq 1 -and $text -match 'Windows went down') '-Status shows it afterwards'
}

Test-Case 'crash in the hang test puts its setting back' {
    New-Board @{ faults = @{ 'exe:m5test' = 'crash' } }
    Invoke-Test @('-Mode', 'full')
    Check ((Get-Board).reg.'DEVKEY|CsfHangTest' -eq 1) 'CsfHangTest was set when it crashed'
    Start-Again
    $r = Get-Result; Show $r
    Check ($null -eq (Get-Board).reg.'DEVKEY|CsfHangTest') 'CsfHangTest is gone'
    Check ((Get-Step $r 'hang').crashed -and (Get-Step $r 'settings').status -eq 'PASS') 'hang crashed, settings as before'
}

Test-Case 'full run: the hang test may reset the GPU, nothing else' {
    New-Board
    Invoke-Test @('-Mode', 'full', '-AllowBlackScreen')
    $r = Get-Result; Show $r; $h = Get-Step $r 'hang'
    Check ($r.result -eq 'PASS') 'PASS'
    Check ($h.status -eq 'PASS' -and @($h.findings).Count -ge 3 -and -not @($h.findings | Where-Object { -not $_.expected }).Count) 'the reset, its event and its dump are listed as expected'
    Check (@((Get-Board).did -eq 'adapter-off').Count -eq 10) 'ten restarts'
    Check ((Get-Step $r 'displays').status -eq 'SKIP') 'one screen: no display arrangements'
}

Test-Case 'the process ends, a step stalls' {
    New-Board @{ faults = @{ 'desk:webgl#1' = 'die'; 'desk:pace#1' = 'stall' }; limits = @{ pacing = 4 } }
    Invoke-Test
    $r = Get-Result; Show $r
    Check ((Get-Step $r 'pacing').detail -match 'no end after 4 s') 'pacing: ended by the supervisor'
    Check ((Get-Step $r 'webgl').detail -match "process ended during this step") 'webgl: the process ended'
    Check ((Get-Step $r 'decode-h264').status -eq 'PASS' -and @($r.steps).Count -eq 13) 'the others ran'
    Check ($r.restarts -eq 0) 'no restart of Windows is claimed'
}

Test-Case 'every screen on the Mali: no restart unless asked' {
    New-Board
    Invoke-Test
    $r = Get-Result; Show $r
    Check ((Get-Step $r 'restart').status -eq 'SKIP' -and -not @((Get-Board).did -eq 'adapter-off').Count) 'the adapter was not touched'
    Check ($r.result -eq 'PASS' -and $text -match '1 SKIP \(a SKIP is not tested\)') 'the skip is counted'
    $m = (Get-Board).screens
    New-Board @{ screens = @(@($m) + [pscustomobject]@{ mali = $false; virtual = $false; width = 1; height = 1; hz = 60; adapter = 'other' }) }
    Invoke-Test; Check ((Get-Step (Get-Result) 'restart').status -eq 'PASS') 'another adapter has a screen: it runs'
    New-Board @{ screens = @(@($m) + [pscustomobject]@{ mali = $false; virtual = $true; width = 1; height = 1; hz = 60; adapter = 'other' }) }
    Invoke-Test; Check ((Get-Step (Get-Result) 'restart').status -eq 'SKIP') 'a virtual screen does not count'
    New-Board @{ faults = @{ 'desk:screens' = 'no answer' } }
    Invoke-Test; Check ((Get-Step (Get-Result) 'restart').status -eq 'SKIP') 'cannot tell: it does not run'
}

# ---------------------------------------------------------------- isolation and 10 bits

$isoTrace = @{ Started = 1; GpuUp = 1; WddmVersion = 0x2000; Build = 9; TdrCount = 0; CsfResetsFull = 0; CsfMmuFaults = 0; CsfIsolate = 1; G610Csg = 1
    CsfResetGen = 4; Edid_Deep = 1; Deep_MaxKhz = 600000; Mset_Clock = 241500; Mset_Status = 0; Mset_Bpc = 8; R88Rb_Vp0Ctrl = 15; R88Rb_WRegion0 = 1 }
$isoReg = @{ 'DEVKEY|G610Csg' = 1 }
function Test-AsBefore($r) {
    $b = Get-Board
    Check ($null -eq $b.reg.'DEVKEY|G610ProcessAs' -and $null -eq $b.reg.'DEVKEY|Hdmi10Bit' -and $null -eq $b.reg.'DEVKEY|UmdVideo10Bit') 'the settings are gone again'
    Check (-not $b.trace.G610ProcessAs -and -not $b.trace.Deep_Setting) 'and the driver runs without them'
    Check ($b.status -eq 'OK' -and -not $b.enabletask -and (Get-Step $r 'settings').status -eq 'PASS') 'adapter on, safety task gone, settings step passes'
}

Test-Case 'isolation, all well' {
    New-Board @{ trace = $isoTrace; reg = $isoReg }
    Invoke-Test @('-Mode', 'isolation', '-AllowBlackScreen')
    $r = Get-Result; Show $r
    Check ($code -eq 0 -and $r.result -eq 'PASS' -and -not @($r.steps | Where-Object status -ne 'PASS').Count) "every step passed (exit $code)"
    Check ((@($r.steps).name -join ' ') -eq 'adapter desktop iso-calm iso-fault iso-badjob iso-endless iso-oom as-on as-memory as-many as-fault as-endless back settings logs') 'the steps, in order'
    Check ((Get-Step $r 'as-on').detail -match 'not as desired') 'what is so without the setting is said'
    Check ((Get-Step $r 'iso-oom').detail -match '3968 MB, refused') 'how much memory was taken'
    Check (@((Get-Board).did -eq 'adapter-off').Count -eq 2) 'two restarts of the adapter'
    Test-AsBefore $r
}

Test-Case 'isolation, what must be found' {
    foreach ($c in @(@{ kind = 'fault'; bad = $true }, 'iso-fault', 'victim 2 .*3 of 900 pictures wrong'), @(@{ kind = 'badjob'; lost = $true }, 'iso-badjob', 'lost its device \(0x887a0006\)'),
        @(@{ kind = 'oom'; silent = $true }, 'iso-oom', 'without a report: Segmentation'), @(@{ kind = 'fault'; everybody = $true }, 'iso-fault', "every program's GPU work"),
        @(@{ kind = 'fault'; toothless = $true }, 'iso-fault', 'nothing was tested'), @(@{ kind = 'fault'; still = 2300 }, 'iso-fault', 'stood still for 2300 ms'),
        @(@{ kind = 'endless'; still = 4500 }, 'iso-endless', 'stood still for 4500 ms')) {
        New-Board @{ trace = $isoTrace; reg = $isoReg; siege = $c[0] }
        Invoke-Test @('-Mode', 'isolation', '-Only', $c[1]); $r = Get-Result; $s = Get-Step $r $c[1]
        Check ($code -eq 1 -and $s.status -eq 'FAIL' -and "$($s.detail) $($s.evidence)" -match $c[2]) "$($c[1]): $($s.detail)"
    }
    New-Board @{ trace = $isoTrace; reg = $isoReg; leaky = $true }
    Invoke-Test @('-Mode', 'isolation', '-AllowBlackScreen', '-Only', 'as-on,as-memory'); $r = Get-Result
    Check ((Get-Step $r 'as-memory').status -eq 'FAIL') "memory read by another program: $((Get-Step $r 'as-memory').detail)"
    New-Board @{ trace = $isoTrace; reg = $isoReg; deaf = @('G610ProcessAs') }
    Invoke-Test @('-Mode', 'isolation', '-AllowBlackScreen', '-Only', 'as-on,as-memory'); $r = Get-Result
    Check ((Get-Step $r 'as-on').status -eq 'FAIL' -and (Get-Step $r 'as-memory').detail -match 'not in effect') 'a setting the driver does not take'
}

Test-Case 'isolation, a blue screen with the setting on' {
    New-Board @{ trace = $isoTrace; reg = $isoReg; faults = @{ 'desk:siege#6' = 'crash' } }
    Invoke-Test @('-Mode', 'isolation', '-AllowBlackScreen')
    Check ((Get-Board).reg.'DEVKEY|G610ProcessAs' -eq 1) 'it crashed with G610ProcessAs 1'
    Start-Again
    $r = Get-Result; Show $r
    Check ((Get-Step $r 'as-fault').crashed -and (Get-Step $r 'as-fault').detail -match "kind 'fault'") 'the step and the attack are named'
    Check ((Get-Step $r 'as-endless').status -eq 'FAIL' -and (Get-Step $r 'as-endless').detail -match 'not in effect') 'what needs the setting does not claim to have run'
    Test-AsBefore $r
}

Test-Case 'isolation, where it cannot run' {
    New-Board @{ trace = $isoTrace; reg = $isoReg }
    Invoke-Test @('-Mode', 'isolation'); $r = Get-Result; Show $r
    Check ((Get-Step $r 'as-on').status -eq 'SKIP' -and (Get-Step $r 'as-memory').status -eq 'SKIP' -and -not @((Get-Board).did -eq 'adapter-off').Count) 'no -AllowBlackScreen: the adapter is not touched'
    New-Board @{ trace = $isoTrace; reg = @{ 'HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers|TdrLimitCount' = 2 } }
    Invoke-Test @('-Mode', 'isolation', '-Only', 'iso-endless')
    Check ((Get-Step (Get-Result) 'iso-endless').detail -match 'TdrLimitCount is 2') 'Windows would give up on the driver: no endless jobs'
    New-Board @{ chip = 'RK3576'; device = 'ACPI\RKCP7402\0' }
    Invoke-Test @('-Mode', 'isolation', '-AllowBlackScreen'); $r = Get-Result
    Check (-not @($r.steps | Where-Object { $_.name -like 'iso-*' -and $_.status -ne 'SKIP' }).Count) 'RK3576: the RK3588 steps are skipped (as-* are G52ProcessAs there)'
    Invoke-Test @('-Only', 'iso-fault'); Check ($code -eq 2 -and $text -match 'needs -Mode isolation') 'a step of another mode is refused'
}

Test-Case '10 bits' {
    New-Board @{ trace = $isoTrace; reg = $isoReg }
    Invoke-Test @('-Mode', 'tenbit', '-AllowBlackScreen'); $r = Get-Result; Show $r
    Check ($code -eq 0 -and (@($r.steps).name -join ' ') -eq 'adapter desktop ten-on ten-decode ten-colour ten-cable ten-plane ten-desktop back settings logs') "the steps, in order (exit $code)"
    Check ((Get-Step $r 'ten-cable').status -eq 'PASS' -and (Get-Step $r 'ten-cable').detail -match '301 MHz|302 MHz') 'the cable is at 10 bits'
    Check ((Get-Step $r 'ten-plane').status -eq 'SKIP' -and (Get-Step $r 'ten-plane').detail -match 'NOT 10 bits') 'the window is not, and that is said'
    Check (-not @($r.steps | Where-Object { $_.status -ne 'PASS' -and $_.name -ne 'ten-plane' }).Count) 'the rest passed'
    Test-AsBefore $r
    New-Board @{ trace = $isoTrace; reg = $isoReg; bpc = 8; tencode = 4; hwmd5 = 'MD5=ffffffffffffffffffffffffffffffff' }
    Invoke-Test @('-Mode', 'tenbit', '-AllowBlackScreen'); $r = Get-Result; Show $r
    Check ((Get-Step $r 'ten-cable').status -eq 'FAIL' -and (Get-Step $r 'ten-colour').status -eq 'FAIL' -and (Get-Step $r 'ten-decode').detail -match 'differ') 'wrong ones are found'
    $t = $isoTrace.Clone(); $t.Edid_Deep = 0
    New-Board @{ trace = $t; reg = $isoReg }
    Invoke-Test @('-Mode', 'tenbit', '-AllowBlackScreen', '-Only', 'ten-on,ten-cable')
    Check ((Get-Step (Get-Result) 'ten-cable').detail -match 'does not offer') 'a monitor without 10 bits: skipped'
}

Test-Case 'Direct3D 11 corrections, all well' {
    New-Board @{ reg = @{ 'DEVKEY|G610Csg' = 3 } }
    Invoke-Test @('-Mode', 'd3d11', '-AllowBlackScreen'); $r = Get-Result; Show $r
    Check ($code -eq 0 -and $r.result -eq 'PASS') "exit code 0 and PASS (got $code)"
    Check ((@($r.steps).name -join ' ') -eq 'adapter desktop d11-off d11-off-video d11-off-webgl d11-on d11-on-video d11-on-webgl d11-arm64 d11-x64 d11-x86 pacing furmark webgl decode-h264 decode-hevc decode-vp9 decode-av1 decode-10bit restart d11-hang back settings logs') 'the steps, in order'
    Check ((Get-Step $r 'd11-off').detail -match '10_1' -and (Get-Step $r 'd11-on').detail -match '11_0') 'both values were in effect'
    Check ((Get-Step $r 'd11-on-video').detail -match 'vp9 in hardware, 2 of 330 dropped' -and (Get-Step $r 'd11-on-video').detail -match 'does not play web-hevc') 'what plays, how, and what does not'
    Check ((Get-Step $r 'd11-hang').detail -match 'right afterwards') 'compute shaders after the hang'
    $b = Get-Board
    Check ($null -eq $b.reg.'DEVKEY|UmdD3D11Fixes' -and $null -eq $b.reg.'DEVKEY|UmdCompute' -and $null -eq $b.reg.'DEVKEY|CsfHangTest') 'the settings are gone again'
    New-Board @{ reg = @{ 'DEVKEY|UmdD3D11Fixes' = 7 } }
    Invoke-Test @('-Mode', 'd3d11', '-AllowBlackScreen')
    Check ($code -eq 0 -and (Get-Board).reg.'DEVKEY|UmdD3D11Fixes' -eq 7) 'a value of the user''s is back'
}

Test-Case 'Direct3D 11 corrections, what is found' {
    foreach ($c in @(@('software', 'd11-on-video', 'vp9: decoder VpxVideoDecoder, with 0 D3D11VideoDecoder'), @('drops', 'd11-on-video', '90 frames dropped, with 0 2'), @('novideo', 'd11-on-video', 'plays with 0 and not with 111'),
            @('still', 'd11-on-video', 'stood still 9 times'), @('deaf', 'd11-on', 'not in effect'), @('x86', 'd11-x86', 'FAIL discard'), @('afterhang', 'd11-hang', 'but cstest'))) {
        New-Board @{ d11 = $c[0] }
        Invoke-Test @('-Mode', 'd3d11', '-Only', "d11-off,d11-off-video,d11-on,d11-on-video,d11-x86,d11-hang"); $r = Get-Result; $s = Get-Step $r $c[1]
        Check ($code -eq 1 -and $s.status -eq 'FAIL' -and $s.detail -match $c[2]) "$($c[0]): $($s.detail)"
    }
    New-Board @{ absent = @('d3d11') }
    Invoke-Test @('-Mode', 'd3d11', '-Only', 'd11-on,d11-x64'); $r = Get-Result
    Check ((Get-Step $r 'd11-on').detail -match 'is not checked' -and (Get-Step $r 'd11-x64').status -eq 'SKIP') 'without the programs: said, not passed'
}

Test-Case 'the adapter does not come back' {
    New-Board @{ faults = @{ 'adapter-on' = 'problem 43' } }
    Invoke-Test '-AllowBlackScreen'
    $r = Get-Result; Show $r
    Check ((Get-Step $r 'restart').detail -match 'did not start: problem 43.*not put back: the adapter is still off') 'said twice: did not start, is still off'
    Check ((Get-Board).enabletask) 'the task that turns it on at the next start stays'
}

Test-Case 'other chips and missing tools' {
    New-Board @{ chip = 'RK3576'; device = 'ACPI\RKCP7402\0'; absent = @('GpuTest', 'm5test') }
    Invoke-Test @('-Mode', 'full'); $r = Get-Result; Show $r
    Check ($r.result -eq 'PASS' -and (Get-Step $r 'hang').status -eq 'SKIP' -and (Get-Step $r 'decode-10bit').status -eq 'PASS' -and (Get-Step $r 'decode-av1').status -eq 'PASS') 'RK3576: no hang test, 10 bit decoded'
    Check ((Get-Step $r 'furmark').detail -match 'GpuTest\.exe not found') 'no GpuTest: skipped with the reason'
    New-Board @{ chip = 'RK3566'; device = 'ACPI\RKCP6402\0' }
    Invoke-Test; $r = Get-Result; Show $r
    Check (@($r.steps | Where-Object { $_.name -like 'decode-*' -and $_.status -eq 'SKIP' }).Count -eq 5) 'RK3566: no decode'
    New-Board @{ absent = @('RKCP0981', 'ffmpeg') }
    Invoke-Test; Check ((Get-Step (Get-Result) 'decode-h264').detail -match 'ffmpeg') 'no ffmpeg: skipped'
    New-Board @{ absent = @('RKCP0981') }
    Invoke-Test; Check ((Get-Step (Get-Result) 'decode-av1').detail -match 'RKCP0981') 'no AV1 decoder device: skipped'
}

Test-Case 'wrong results are found' {
    New-Board @{ hwmd5 = 'MD5=ffffffffffffffffffffffffffffffff'; webgl = 'OK n=9 bad=12 fps=59.8 err=0 renderer=ANGLE (Mali-G610)'; score = 0 }
    Invoke-Test; $r = Get-Result; Show $r
    Check ((Get-Step $r 'decode-h264').detail -match 'differ') 'decoded pictures differ'
    Check ((Get-Step $r 'webgl').detail -match '12 of 65536') 'pixel positions'
    Check ((Get-Step $r 'furmark').detail -match 'no score') 'an old score does not count'
    New-Board @{ hwmd5 = ''; hwerr = 'Impossible to convert between the formats'; webgl = 'OK n=9 bad=0 fps=59.8 err=0 renderer=SwiftShader' }
    Invoke-Test; $r = Get-Result
    Check ((Get-Step $r 'decode-hevc').detail -match 'no hardware decode' -and (Get-Step $r 'webgl').detail -match 'not on the Mali') 'software instead of the Mali'
}

Test-Case 'a setting changed behind the test' {
    New-Board @{ reg = @{ 'DEVKEY|G610Csg' = 3; 'S|WddmProbe' = 0x2400 }; faults = @{} }
    Invoke-Test '-NoWait'
    for ($i = 0; $i -lt 200 -and @((Get-Board).did) -notcontains 'desk:webgl'; $i++) { Start-Sleep -Milliseconds 50 }
    # The world file has one writer at a time only by luck: try until it stays.
    for ($i = 0; $i -lt 40; $i++) { try { $w = Get-Board; $w.reg.PSObject.Properties.Remove('S|WddmProbe'); [IO.File]::WriteAllText("$board/world.json", (ConvertTo-Json $w -Depth 8)); Start-Sleep -Milliseconds 40; if ($null -eq (Get-Board).reg.'S|WddmProbe') { break } } catch { } }
    for ($i = 0; $i -lt 300 -and -not (Test-Path "$(Get-RunDir)/result.json"); $i++) { Start-Sleep -Milliseconds 200 }
    $r = Get-Result; $s = Get-Step $r 'settings'
    Check ($s.status -eq 'FAIL' -and $s.detail -match 'WddmProbe; put back' -and (Get-Board).reg.'S|WddmProbe' -eq 0x2400) "named and put back ($($s.detail))"
}

Test-Case 'the search of the logs proves itself' {
    New-Board @{ nomarker = $true }
    Invoke-Test; $r = Get-Result
    Check ((Get-Step $r 'logs').status -eq 'FAIL' -and (Get-Step $r 'logs').evidence -match 'own mark') 'its own mark missing: FAIL'
}

Test-Case 'three crashes, then nobody logs on' {
    New-Board @{ faults = @{ 'desk:screens' = 'crash'; 'desk:pace' = 'crash'; 'desk:furmark' = 'crash' } }
    Invoke-Test; Start-Again; Start-Again; Start-Again
    $r = Get-Result; Show $r
    Check ($r.crashes -eq 3 -and (Get-Step $r 'webgl').detail -match 'not run: 3 steps') 'stops after three'
    Check ((Get-Step $r 'logs').status -eq 'FAIL' -and (Get-Step $r 'settings').status -eq 'PASS') 'the last two still run'
    New-Board @{ user = '' }
    Invoke-Test; Check ($code -eq 2 -and $text -match 'nobody is logged on') 'nobody logged on: does not start'
    Invoke-Test '-NoDesktop'; $r = Get-Result
    Check ((Get-Step $r 'webgl').status -eq 'SKIP' -and (Get-Step $r 'adapter').status -eq 'PASS') '-NoDesktop: skips'
}

Test-Case 'stopped by hand' {
    New-Board @{ faults = @{ 'exe:m5test' = 'stall' } }
    Invoke-Test @('-Mode', 'full', '-NoWait')
    for ($i = 0; $i -lt 400 -and @((Get-Board).did) -notcontains 'exe:m5test'; $i++) { Start-Sleep -Milliseconds 100 }
    Check ((Get-Board).reg.'DEVKEY|CsfHangTest' -eq 1) 'in the middle of the hang test'
    Invoke-Test; Check ($code -eq 2 -and $text -match 'is running') 'a second test is refused'
    Invoke-Test '-Stop'
    Check ($text -match 'everything put back' -and $null -eq (Get-Board).reg.'DEVKEY|CsfHangTest') "-Stop puts it back"
}

# ---------------------------------------------------------------- pieces

Test-Case 'journal, report and comparison' {
    New-Board
    . $source
    $script:RunDir = "$board/j"; [void](New-Item -ItemType Directory $script:RunDir)
    Add-Journal 'start' @{ config = @{ mode = 'quick'; chip = 'RK3588' }; plan = @(Get-Plan 'quick' @()); settings = @(); boot = '1'; cursor = @{ System = 1 } }
    Add-Journal 'begin' @{ name = 'adapter'; limit = 5 }
    [IO.File]::AppendAllText("$script:RunDir/journal.jsonl", '{"ev":"result","name":"adap' + "`0`0`0")
    Add-Journal 'mark' @{ text = 'here' }
    $s = Get-RunState $script:RunDir
    Check ($s.open.name -eq 'adapter' -and $s.marks[0] -eq 'here' -and -not $s.results.Count) 'a torn line loses itself only'
    $r = New-Report $script:RunDir
    Check ($r.result -eq 'FAIL' -and -not @($r.steps | Where-Object { $_.detail -ne 'did not run' }).Count) 'steps without a result are FAIL: did not run'
    Check ((Get-Plan 'quick' @('restart')).name -join ' ' -eq 'restart settings logs') '-Only keeps the last two'

    $mk = { param($score, $p99, $st) [pscustomobject]@{ schema = 1; chip = 'RK3588'; mode = 'quick'; driver = '1'; settings = @([pscustomobject]@{ key = 'D'; name = 'G610Csg'; value = $score })
        steps = @([pscustomobject]@{ name = 'furmark'; status = 'PASS'; metrics = [pscustomobject]@{ score = $score; p99 = $p99 } }, [pscustomobject]@{ name = 'webgl'; status = $st; metrics = [pscustomobject]@{} }) } }
    $c = Compare-Report (& $mk 500 24 'PASS') (& $mk 480 27 'PASS')
    Check (-not $c.worse.Count) 'small changes are noise'
    $c = Compare-Report (& $mk 500 24 'PASS') (& $mk 400 50 'SKIP')
    Check (($c.worse -join ',') -eq 'furmark score,furmark p99,webgl') "slower, and no longer tested: $($c.worse -join ',')"
    Check (($c.lines -join ' ') -match 'setting G610Csg: 500 -> 400') 'a changed setting is shown'
    $c = Compare-Report (& $mk 400 50 'FAIL') (& $mk 500 24 'PASS'); Check (-not $c.worse.Count) 'faster is not worse'
}

Test-Case 'what events mean' {
    . $source
    function E($l, $p, $id, $lv, $d) { Get-EventMeaning ([pscustomobject]@{ log = $l; provider = $p; id = $id; level = $lv; data = @($d); text = 't' }) }
    Check ((E 'System' 'Display' 4101 3 @('maliwddm')).kind -eq 'tdr') '4101'
    Check ((E 'System' 'Microsoft-Windows-Kernel-Power' 41 1 @('278')).text -match '0x116') '41 with a code'
    Check ((E 'System' 'Microsoft-Windows-Kernel-Power' 41 1 @('0')).text -match 'without a blue screen') '41 without'
    Check ((E 'Application' 'Windows Error Reporting' 1001 4 @('', '0', 'LiveKernelEvent', 'x', '', '141')).text -eq 'LiveKernelEvent 141') 'live kernel event'
    Check ($null -eq (E 'Application' 'Windows Error Reporting' 1001 4 @('', '0', 'APPCRASH', 'x', '', 'a.exe'))) 'a report of an older crash is not a new one'
    Check ((E 'System' 'User32' 1074 4 @('TrustedInstaller.exe')).kind -eq 'restart') 'a planned restart'
    Check ((E 'System' 'disk' 7 2 @()).kind -eq 'note' -and $null -eq (E 'System' 'disk' 7 4 @())) 'other errors are noted'
}

# ---------------------------------------------------------------- Windows itself

if ($windows) {
    Test-Case 'windows: crashes are found in the real logs' {
        New-Board
        . $source
        function Read-Trace { @{ TdrCount = 0 } }
        $script:Dev = 'x'
        foreach ($l in 'System', 'Application') {
            $h = Get-LogHead $l; Write-LogMarker $l 'ci'
            Check (@(Get-LogEvents $l $h | Where-Object { $_.provider -eq $Markers[$l] }).Count -eq 1) "own mark in the $l log"
        }
        $script:Cursor = New-Cursor
        Check (-not @(Get-Health | Where-Object kind -in 'blind', 'appcrash').Count) 'nothing at first'
        $p = Start-Process powershell.exe -ArgumentList '-NoProfile', '-Command', '[Environment]::FailFast(''board-test'')' -PassThru -WindowStyle Hidden
        [void]$p.WaitForExit(60000)
        $f = @(); [void](Wait-For { $script:f = @($script:f) + @(Get-Health); @($script:f | Where-Object kind -eq 'appcrash').Count } 60 2)
        Check (@($script:f | Where-Object { $_.kind -eq 'appcrash' -and $_.app -eq 'powershell.exe' }).Count -ge 1) "a crash of powershell.exe: $((@($script:f) | Where-Object { $_ } | ForEach-Object { "$($_.kind) $($_.text)" }) -join '; ')"
        Check (-not @($script:f | Where-Object kind -eq 'blind').Count) 'no gap in the record numbers'
        Remove-LogMarkers
        Check (-not (Test-Path 'HKLM:\SYSTEM\CurrentControlSet\Services\EventLog\Application\board-test-app')) 'the event sources are gone again'
    }

    Test-Case 'windows: registry settings' {
        New-Board
        . $source
        $k = 'HKLM:\SOFTWARE\board-test-ci'; [void](New-Item $k -Force); Write-RegDword $k 'Old' -5
        function Get-MaliDevice { [pscustomobject]@{ status = 'OK'; problem = 0 } }
        $script:RunDir = "$board/reg"; [void](New-Item -ItemType Directory $script:RunDir)
        Set-TestSetting $k 'Old' 1; Set-TestSetting $k 'New' 2; Set-TestSetting $k 'Old' 3
        Check ((Read-RegValue $k 'Old') -eq 3 -and (Read-RegValue $k 'New') -eq 2) 'set'
        $left = Restore-All
        Check (-not $left.Count -and (Read-RegValue $k 'Old') -eq -5 -and $null -eq (Read-RegValue $k 'New')) "back to the first value, and gone $left"
        Remove-Item $k
    }

    Test-Case 'windows: the task that turns the adapter on' {
        . $source
        Set-EnableTask 'ACPI\RKCP7410\0'
        $t = Get-ScheduledTask $EnableTask
        Check ($t.Actions[0].Arguments -eq '/enable-device "ACPI\RKCP7410\0"' -and $t.Principal.UserId -in 'SYSTEM', 'S-1-5-18' -and @($t.Triggers).Count -eq 2) 'SYSTEM, once and at every start'
        Remove-EnableTask
        Check (-not (Get-ScheduledTask $EnableTask -ErrorAction SilentlyContinue)) 'removed'
    }

    Test-Case 'windows: as real SYSTEM tasks, killed and started again' {
        New-Board @{ realtasks = $true; faults = @{ 'desk:webgl#1' = 'stall' } }
        Invoke-Test '-NoWait'
        Check ($code -eq 0) "started ($text)"
        for ($i = 0; $i -lt 300 -and @((Get-Board).did) -notcontains 'desk:webgl'; $i++) { Start-Sleep -Milliseconds 200 }
        Check (@((Get-Board).did) -contains 'desk:webgl') 'the engine works in its task'
        $j = "$(Get-RunDir)\board-test.ps1"
        Check (-not ((Get-Acl $j).Access | Where-Object { $_.IdentityReference -match 'Users$' -and "$($_.FileSystemRights)" -match 'Write|Modify|Full' })) 'users cannot change what SYSTEM runs'
        Stop-ScheduledTask 'board-test'
        Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object { $_.CommandLine -like '*-Engine*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force }
        $w = Get-Board; $w.boot++; [IO.File]::WriteAllText("$board/world.json", (ConvertTo-Json $w -Depth 8))
        Start-ScheduledTask 'board-test'
        for ($i = 0; $i -lt 400 -and -not (Test-Path "$(Get-RunDir)\result.json"); $i++) { Start-Sleep -Milliseconds 500 }
        $r = Get-Result; Show $r
        Check ((Get-Step $r 'webgl').crashed -and (Get-Step $r 'decode-av1').status -eq 'PASS' -and @($r.steps).Count -eq 13) 'resumed after webgl'
        Start-Sleep 3
        Check (-not (Get-ScheduledTask 'board-test*' -ErrorAction SilentlyContinue)) 'no task is left'
    }

    Test-Case 'windows: no Mali here' {
        New-Board
        Copy-Item $source "$board/board-test.ps1" -Force
        Invoke-Test; Check ($code -eq 2 -and $text -match 'no Mali') "refused: $text"
    }

    Test-Case 'windows: desktop helpers' {
        New-Board
        . $source
        Add-Type -TypeDefinition $script:Native
        Check ([Runtime.InteropServices.Marshal]::SizeOf([type][BtDesk+PATH]) -eq 72 -and [Runtime.InteropServices.Marshal]::SizeOf([type][BtDesk+MODE]) -eq 64) 'structure sizes'
        try { $s = Desk-screens $null; Write-Host "          screens: $(ConvertTo-Json $s -Compress -Depth 4)" } catch { Write-Host "          no screens in this session: $($_.Exception.Message)" }
        try { $p = Desk-pace @{ seconds = 3 }; Write-Host "          pace: $(ConvertTo-Json $p -Compress)" } catch { Write-Host "          no composed desktop: $($_.Exception.Message)" }
        $Run = $board; $Id = 'x-1'; [void](New-Item -ItemType Directory "$board\desk")
        $r = Desk-exec @{ exe = "$env:SystemRoot\System32\cmd.exe"; arg = '/c echo hello & exit 3'; seconds = 20 }
        Check ($r.code -eq 3 -and $r.out -match 'hello') 'a program and its answer'
        $r = Desk-exec @{ exe = "$env:SystemRoot\System32\ping.exe"; arg = '-n 30 127.0.0.1'; seconds = 2 }
        Check ($r.timedout) 'a program that does not end is ended'
        $e = Find-Edge
        if ($e) {
            # No GPU here, and which software renderer survives in Edge
            # changes: one of them has to draw the page right.
            $good = $false
            foreach ($g in '--use-angle=swiftshader', '--use-angle=swiftshader-webgl', '--use-angle=d3d11-warp', '') {
                $Id = "x-$([guid]::NewGuid().ToString('N').Substring(0, 6))"
                try { $t = (Desk-webgl @{ exe = $e; flags = "--headless=new --enable-unsafe-swiftshader $g"; hold = 1 }).title } catch { $t = $_.Exception.Message }
                Write-Host "          Edge $g`: $t"
                if ($t -match '^OK n=\d+ bad=0 fps=[\d.]+ err=0 renderer=') { $good = $true; break }
            }
            Check $good 'the page draws in Edge with a software renderer'
            # Its own decoders and no hardware: that clips play and are counted.
            $Id = "x-$([guid]::NewGuid().ToString('N').Substring(0, 6))"
            $c = @(Get-ChildItem "$here\clips\web" -Filter 'web-*' | Sort-Object Name | ForEach-Object { $_.FullName })
            try { $v = @((Desk-edgevideo @{ exe = $e; flags = '--headless=new'; clips = $c; seconds = 4; nopace = $true }).clips) } catch { $v = @(); Write-Host "          $($_.Exception.Message)" }
            foreach ($x in $v) { Write-Host "          $(Format-Clip $x)"; foreach ($l in @($x.log)) { Write-Host "            $l" } }
            Check ($v.Count -eq 4 -and @($v | Where-Object { $_.name -like '*vp9*' -and $_.play -eq 'playing' -and $_.frames -gt 30 -and $_.decoder }).Count -eq 1) 'VP9 plays in Edge, and its decoder and frames are read'
        } else { Write-Host '          no Edge on this machine' }
    }
}

if ($windows -and $Tools) {
    # The programs themselves, on WARP: what they say of a good run, and
    # that they see a bad one.
    $siegetest = Join-Path $Tools 'siegetest.exe'; $isotest = Join-Path $Tools 'isotest.exe'
    function Invoke-Tool([string]$Exe, [string]$Arg, [int]$Sec) { $r = Invoke-Exe $Exe $Arg $Sec; Write-Host "          $Arg -> $($r.code)"; foreach ($l in "$($r.out)$($r.err)" -split "`r?`n") { if ($l.Trim()) { Write-Host "            $l" } }; $r }

    # A fresh runner has Windows' account set-up or the Start menu over every
    # other window: end what draws them.
    if ($env:GITHUB_ACTIONS) {
        Add-Type -Namespace Ci -Name Win -MemberDefinition @'
[StructLayout(LayoutKind.Sequential)] public struct P { public int x, y; }
[DllImport("user32.dll")] static extern IntPtr WindowFromPoint(P p);
[DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr h, uint f);
[DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, System.Text.StringBuilder s, int n);
[DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
// The process of a shell window at x, y; 0 when none is there.
public static int Shell(int x, int y) {
    P p; p.x = x; p.y = y; IntPtr h = GetAncestor(WindowFromPoint(p), 2); uint id = 0;
    var s = new System.Text.StringBuilder(64); GetClassNameW(h, s, 64);
    if (s.ToString() == "Windows.UI.Core.CoreWindow") GetWindowThreadProcessId(h, out id);
    return (int)id; }
'@
        for ($i = 0; $i -lt 15; $i++) {
            $on = @(foreach ($x in 100, 170, 300, 600) { foreach ($y in 100, 170, 300, 500) { [Ci.Win]::Shell($x, $y) } }) | Where-Object { $_ } | Select-Object -Unique
            if (-not $on) { break }
            foreach ($o in $on) { Write-Host "closing $((Get-Process -Id $o -ErrorAction SilentlyContinue).Name), which covers the screen"; Stop-Process -Id $o -Force -ErrorAction SilentlyContinue }
            Start-Sleep 2
        }
    }

    Test-Case 'windows: siegetest on WARP' {
        New-Board
        . $source
        $r = Invoke-Tool $siegetest 'victim 5 1 warp' 60; $v = Read-Victim $r.out
        Check ($r.code -eq 0 -and $v.frames -ge 5 -and -not $v.bad -and -not $v.lost) 'a victim draws and finds its picture right'
        $r = Invoke-Tool $siegetest 'victim 4 2 warp break=3' 60
        Check ($r.code -eq 1 -and @(Get-VictimFaults @($r.out) 1 60000) -match '1 of \d+ pictures wrong') 'one wrong picture is found'
        $r = Invoke-Tool $siegetest 'victim 4 2 warp lose=3' 60
        Check ($r.code -eq 1 -and @(Get-VictimFaults @($r.out) 1 60000) -match 'lost its device') 'a lost device is found'
        $r = Invoke-Tool $siegetest 'victim 5 4 warp window' 60
        Check ($r.code -eq 0 -and -not @(Get-VictimFaults @($r.out) 1 6000).Count) 'a window, and what the screen shows of it'
        $r = Invoke-Tool $siegetest 'victim 3 4 warp window break=2' 60
        Check ($r.code -eq 1 -and @(Get-VictimFaults @($r.out) 1 6000) -match 'pictures wrong') 'a wrong one is found'
        $r = Invoke-Tool $siegetest 'oom 6 warp cap=256' 60
        Check ($r.code -eq 0 -and $r.out -match 'OOM rounds=[1-9]\d* most_mb=(256|240) stop=(cap|time|ram)') 'memory taken and given back'
        $r = Invoke-Tool $siegetest 'ten warp' 90
        Check ($r.code -eq 4 -or ($r.code -eq 0 -and @([regex]::Matches($r.out, 'TEN PASS')).Count -ge 3)) 'the 10-bit pictures'
        $r = Invoke-Tool $siegetest "attack 2 3 2 `"$env:SystemRoot\System32\ping.exe`" -n 30 127.0.0.1" 60
        Check ($r.code -eq 1 -and $r.out -match 'ATTACKS rounds=2 failed=0 killed=2' -and @(Get-AttackFaults 'fault' $r.out 2) -match 'did not end') 'an attacker that does not end is ended'
        $r = Invoke-Tool $siegetest "attack 2 1 20 `"$siegetest`" endless warp" 60
        Check ($r.out -match 'ENDLESS ended=1' -and @(Get-AttackFaults 'endless' $r.out 2) -match 'was not one') 'an endless job that ends is not taken for one'
        foreach ($a in 'victim 2 1', 'endless', 'oom 2', 'ten') { $r = Invoke-Tool $siegetest $a 30; Check ($r.code -eq 3) "no Mali: $a answers 3" }
        foreach ($a in '--attack fault 2', '--attack badjob 2', '--state') { $r = Invoke-Tool $isotest $a 30; Check ($r.code -eq 3) "no Mali: isotest $a answers 3" }
    }

    Test-Case 'windows: a whole siege on WARP' {
        New-Board
        . $source
        Add-Type -TypeDefinition $script:Native
        $Run = $board; $Id = 's'; [void](New-Item -ItemType Directory "$board\desk")
        $p = @{ kind = 'oom'; exe = $siegetest; iso = $isotest; rounds = 1; gap = 18; limit = 30; seconds = 24; warp = $true; instead = "`"$siegetest`" oom 6 warp cap=128" }
        try { $r = Desk-siege $p } catch { $r = $null; Write-Host "          $($_.Exception.Message)" }
        if ($r) {
            Write-Host "          $(Format-Pace $r)"; @($r.victims) + @($r.attack) + @($r.after) | ForEach-Object { Write-Host "          $_" }
            $mem = @($r.victims)[0..2]
            Check (-not @(Get-VictimFaults $mem 3 60000 | Where-Object { $_ -notmatch 'only' }).Count) 'three victims next to an attacker'
            Check (-not @(Get-AttackFaults 'oom' $r.attack 1).Count) 'the attack'
            Check (-not @(Get-VictimFaults @(@($r.victims)[3]) 1 6000).Count) 'the window'
            Check (-not @(Get-VictimFaults $r.after 1 60000 | Where-Object { $_ -notmatch 'only' }).Count) 'one started afterwards'
        } else { Write-Host '          no composed desktop in this session' ; Check $false 'the siege ran' }
        Check (-not @(Get-Process siegetest -ErrorAction SilentlyContinue).Count) 'nothing is left running'
        $r = Desk-execas @{ exe = $siegetest; name = 'd3dprobe.exe'; arg = 'ten warp'; seconds = 60 }
        Check ($r.code -in 0, 4 -and (Test-Path "$board\desk\s\d3dprobe.exe")) 'a program under another name'
    }
}

Write-Host "`n$checks checks, $($failures.Count) wrong"
foreach ($f in $failures) { Write-Host "  $f" }
exit [int]($failures.Count -gt 0)

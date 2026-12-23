# mock.ps1 - a pretend board for tools/windows/board-test.ps1. run.ps1 makes a
# copy of the script that loads this file after its own functions, so these
# replace the ones that touch the hardware. The board is world.json, next to
# this file; it survives a "crash", as a real board's registry does.
#
# world.faults: what goes wrong, "<action>#<n>" (the n-th time) or "<action>"
# (every time) -> what. Actions: adapter-off, adapter-on, desk:<kind>, exe:<name>.
#   crash     a blue screen: Windows restarts, this process is gone
#   die       only the engine's process ends
#   stall     no end
#   dwmcrash  dwm.exe crashes and comes back
#   any other text: the action's own error
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

$script:World = Join-Path $PSScriptRoot 'world.json'
# The command and the engine read and write at the same time.
function Get-World { for ($i = 0; ; $i++) { try { $w = ConvertFrom-Json ([IO.File]::ReadAllText($script:World)); if ($w.device) { return $w } } catch { }; if ($i -gt 100) { throw 'no world' }; Start-Sleep -Milliseconds 10 } }
function Set-World($w) { for ($i = 0; ; $i++) { try { Write-Text $script:World (ConvertTo-Json $w -Depth 8); return } catch { if ($i -gt 100) { throw } }; Start-Sleep -Milliseconds 10 } }
function Add-Event($w, [string]$Log, [string]$Provider, [int]$EventId, [int]$Level, $Data) {
    $w.record++
    $w.events = @($w.events) + [pscustomobject]@{ log = $Log; record = $w.record; id = $EventId; provider = $Provider; level = $Level; at = (Now); data = @($Data); text = "$Provider $EventId" }
}

function Stop-Everything($w) { if ($w.supervisor) { Stop-Process -Id $w.supervisor -Force -ErrorAction SilentlyContinue }; Stop-Process -Id $PID -Force; Start-Sleep 60 }

# Counts an action and does what the world has in store for it.
function Invoke-Fault([string]$Action) {
    $w = Get-World
    $w.did = @($w.did) + $Action; $w.engine = $PID
    $n = @($w.did | Where-Object { $_ -eq $Action }).Count
    $f = $w.faults."$Action#$n"; if (-not $f) { $f = $w.faults.$Action }
    if ($f -eq 'crash') {
        $w.boot++
        Add-Event $w 'System' 'Microsoft-Windows-Kernel-Power' 41 1 @('26', '0x5100')
        Add-Event $w 'System' 'Microsoft-Windows-WER-SystemErrorReporting' 1001 2 @('0x0000001a (0x5100)')
        $w.dumps = @($w.dumps) + "C:\Windows\Minidump\$($w.boot).dmp 20261222120000"
        $w.dwm = @(1000 + $w.boot); $w.trace.TdrCount = 0
        if ($w.nologon) { $w.user = '' }
        Set-World $w; Stop-Everything $w
    }
    if ($f -eq 'dwmcrash') {
        Add-Event $w 'Application' 'Application Error' 1000 2 @('dwm.exe', '10', '0', 'd3d10umd.dll', '1', '0', 'c0000005', '0', '0')
        $w.dwm = @([int]@($w.dwm)[0] + 1)
        $f = ''
    }
    Set-World $w
    if ($f -eq 'die') { Stop-Process -Id $PID -Force; Start-Sleep 60 }
    if ($f -eq 'stall') { Start-Sleep 600 }
    "$f"
}

$script:RealStart = ${function:Start-EngineProcess}
function Start-EngineProcess {
    $w = Get-World; $w.supervisor = $PID; Set-World $w
    if ($w.realtasks) { return & $script:RealStart }
    Start-Process (Get-Process -Id $PID).Path -ArgumentList (Get-SelfArguments $script:RunDir '-Engine') -PassThru -RedirectStandardError (Join-Path $PSScriptRoot 'engine-err.txt')
}
if (-not (Get-World).realtasks) {
    function New-RunDirectory([string]$Dir) { [void](New-Item -ItemType Directory -Force "$Dir/desk"); Copy-Item -LiteralPath $script:Self "$Dir/board-test.ps1"; Copy-Item -LiteralPath $script:More "$Dir/board-test-more.ps1" }
    function Register-Engine([string]$Dir) {
        $p = Start-Process (Get-Process -Id $PID).Path -ArgumentList (Get-SelfArguments $Dir '-Supervise') -PassThru -RedirectStandardError (Join-Path $PSScriptRoot 'supervisor-err.txt') -RedirectStandardOutput (Join-Path $PSScriptRoot 'supervisor-out.txt')
        $w = Get-World; $w.supervisor = $p.Id; Set-World $w
    }
    function Test-EngineRunning { $w = Get-World; $w.supervisor -and [bool](Get-Process -Id $w.supervisor -ErrorAction SilentlyContinue) }
    function Unregister-Engine { }
    function Stop-EngineTask { if (Test-EngineRunning) { Stop-Process -Id (Get-World).supervisor -Force }; if ((Get-World).engine) { Stop-Process -Id (Get-World).engine -Force -ErrorAction SilentlyContinue } }
    function Test-Admin { $true }
}

# Fifty times faster; a wait still ends when its own clock says so.
function Pause-Sec([double]$s) { Start-Sleep -Milliseconds ([int][math]::Max(5, $s * 20)) }
$l = (Get-World).limits
if ($l) { foreach ($s in $script:Steps) { if ($l.($s.name)) { $s.limit = $l.($s.name) } } }

function Get-MaliDevice { $w = Get-World; if ($w.device) { [pscustomobject]@{ id = $w.device; chip = $w.chip; name = "Mock $($w.chip)"; status = $w.status; problem = $w.problem } } }
function Test-Device([string]$HwId) { (Get-World).absent -notcontains $HwId }
function Get-DriverInfo { [pscustomobject]@{ version = '1.2.3.4'; date = '2026-12-22'; inf = 'oem1.inf' } }
function Get-WindowsInfo { '26300.1 26H2' }
function Read-Trace { $h = @{}; foreach ($p in (Get-World).trace.PSObject.Properties) { $h[$p.Name] = $p.Value }; $h }
function Get-DeviceKey([string]$DevId) { 'DEVKEY' }
function Read-RegValue([string]$Path, [string]$Name) { (Get-World).reg."$Path|$Name" }
function Write-RegDword([string]$Path, [string]$Name, $Value) { $w = Get-World; $w.reg | Add-Member -NotePropertyName "$Path|$Name" -NotePropertyValue $Value -Force; Set-World $w }
function Remove-RegValue([string]$Path, [string]$Name) { $w = Get-World; $w.reg.PSObject.Properties.Remove("$Path|$Name"); Set-World $w }
function Read-Settings { foreach ($p in (Get-World).reg.PSObject.Properties) { $k = $p.Name -split '\|'; [pscustomobject]@{ path = $k[0]; name = $k[1]; value = $p.Value } } }

function Set-AdapterState([string]$DevId, [bool]$On) {
    if (-not $On) { $w = Get-World; $w.status = 'Error'; $w.problem = 22; Set-World $w }
    $f = Invoke-Fault "adapter-$(if ($On) { 'on' } else { 'off' })"
    if ($On -and -not $f) {
        # The driver starts: its counters are 0 and it reads its settings.
        $w = Get-World; $w.status = 'OK'; $w.problem = 0
        foreach ($c in 'TdrCount', 'CsfMmuFaults', 'CsfCsFatals', 'CsfResetsEngine') { $w.trace | Add-Member -NotePropertyName $c -NotePropertyValue 0 -Force }
        $ten = [int]($w.reg.'DEVKEY|Hdmi10Bit'); $bpc = $(if ($ten) { $w.bpc } else { 8 })
        foreach ($c in @(@('G610ProcessAs', [int]($w.reg.'DEVKEY|G610ProcessAs')), @('Deep_Setting', $ten), @('Mset_Bpc', $bpc), @('Mset_Tmds', [int](241500 * $bpc / 8)))) {
            if ($w.deaf -notcontains $c[0]) { $w.trace | Add-Member -NotePropertyName $c[0] -NotePropertyValue $c[1] -Force }
        }
        Set-World $w
    }
    $f
}
function Set-EnableTask { $w = Get-World; $w.enabletask = $true; Set-World $w }
function Remove-EnableTask { $w = Get-World; $w.enabletask = $false; Set-World $w }
function Get-BootId { "$((Get-World).boot)" }
function Get-DwmIds { @((Get-World).dwm) }
function Get-DumpNames { @((Get-World).dumps) }
if (-not (Get-World).realtasks) {
    function Get-LogHead([string]$Log) { [long](Get-World).record }
    function Get-LogEvents([string]$Log, [long]$After) {
        $w = Get-World
        if ($w.blind -eq $Log) { throw 'access denied' }
        # One numbering for both logs here; a real log has its own.
        @($w.events) | Where-Object { $_ -and $_.record -gt $After } | ForEach-Object { if ($_.log -eq $Log) { $_ } else { [pscustomobject]@{ log = $Log; record = $_.record; id = 0; provider = 'other'; level = 4; data = @(); text = '' } } }
    }
    function Write-LogMarker([string]$Log, [string]$Text) { $w = Get-World; if (-not $w.nomarker) { Add-Event $w $Log $script:Markers[$Log] 900 4 @($Text) } else { Add-Event $w $Log 'other' 1 4 @() }; Set-World $w }
    function Remove-LogMarkers { }
}
function Get-DesktopUser { (Get-World).user }
function Start-Awake { $w = Get-World; $w.awake++; Set-World $w }
function Stop-Desk { }
function Stop-Load { $w = Get-World; $w.load = $false; Set-World $w }
function Test-Load { (Get-World).load }

function Invoke-Desk([string]$Kind, $Params = @{}, [int]$Sec = 60) {
    if (-not (Get-World).user) { return [pscustomobject]@{ error = 'nobody is logged on' } }
    $f = Invoke-Fault "desk:$Kind"
    if ($f) { return [pscustomobject]@{ error = $f } }
    $w = Get-World
    $pace = @{ hz = 60; frames = 600; errors = 0; fps = 59.9; p50 = 16.6; p95 = 21.0; p99 = 24.0; max = 31.0; over40 = 0; over60 = 0; over100 = 0 }
    $r = switch ($Kind) {
        'screens' { @{ screens = @($w.screens); connected = @($w.screens).Count; topology = 1; locked = $false; composed = $true } }
        'pace' { $pace }
        'furmark' { $pace.score = $w.score; $pace.row = "fur,$($w.score)"; $pace }
        'load' { $w.load = $true; Set-World $w; @{ pid = 1 } }
        'webgl' { @{ title = $w.webgl } }
        'settopology' { @{ code = 0; active = 2 } }
        'siege' { Get-MockSiege $w $Params $pace }
        'execas' { @{ code = $w.tencode; timedout = $false; out = $(if ($w.tencode) { 'P010 is not offered (support 0x00000000)' } else { (@('TEN PASS x: 0 of 65536 pixels off') * 5) -join "`n" }); err = ''; ms = 200 } }
        'edgevideo' { Get-MockVideo $w }
        'exec' { if ("$($Params.exe)" -match '(cstest|d3d11gaps)\.exe$') { return Get-MockProgram $w "$($Params.exe)" "$($Params.arg)" }
            if ("$($Params.arg)" -like '--many*') { return [pscustomobject]@{ code = 0; timedout = $false; out = "  90210 right jobs of the good programs`nPASS: every job of every good program came out right"; err = ''; ms = 200 } }
            @{ code = 0; timedout = $false; out = $w.hwmd5; err = $w.hwerr; ms = 200 } }
    }
    ConvertFrom-Json (ConvertTo-Json ([pscustomobject]$r) -Depth 6)
}

# The victims and the attacker of a siege; world.siege says what goes wrong.
# Direct3D 11: as UmdD3D11Fixes in world.reg says; world.d11 breaks it.
function Get-MockProgram($w, [string]$Exe, [string]$Arg) {
    $on = $w.reg.'DEVKEY|UmdD3D11Fixes' -and $w.d11 -ne 'deaf'
    if (-not $on) { return [pscustomobject]@{ code = 3; timedout = $false; out = "adapter 0: Mali-G610`nfeature level 10_1`nnot at 11_0"; err = ''; ms = 200 } }
    $bad = $w.d11 -eq $(Split-Path (Split-Path $Exe) -Leaf) -and $Exe -like '*d3d11gaps*' -and $Arg -notlike '*only=*'
    if ($w.d11 -eq 'afterhang' -and $Exe -like '*cstest*' -and @($w.did) -contains 'exe:m5test') { $bad = $true }
    $l = @('adapter 0: Mali-G610', 'feature level 11_0', 'PASS event query (6 words)') + $(if ($bad) { 'FAIL discard: 3 of 260 words' }) + "done, $([int]$bad) failed"
    [pscustomobject]@{ code = [int]$bad; timedout = $false; out = $l -join "`n"; err = ''; ms = 4000 }
}
function Get-MockVideo($w) {
    $on = [bool]$w.reg.'DEVKEY|UmdD3D11Fixes'
    @{ clips = @(foreach ($n in 'web-av1.mp4', 'web-h264.mp4', 'web-hevc.mp4', 'web-vp9.webm') {
        $o = @{ name = $n; play = 'playing'; decoder = 'D3D11VideoDecoder'; platform = $true; frames = 330; dropped = 2; err = ''; fps = 59.8; p99 = 24.0; over100 = 0; log = @() }
        if ($n -like '*hevc*') { $o.play = 'NotSupportedError: no supported sources'; $o.decoder = ''; $o.platform = $false; $o.frames = 0; $o.dropped = 0 }
        if ($on -and $n -like '*vp9*') { switch ($w.d11) { 'software' { $o.decoder = 'VpxVideoDecoder'; $o.platform = $false } 'drops' { $o.dropped = 90 } 'novideo' { $o.err = '3 PIPELINE_ERROR_DECODE' } 'still' { $o.over100 = 9 } } }
        $o }) }
}

function Get-MockSiege($w, $Params, $pace) {
    $s = $w.siege; $k = $Params.kind; $n = [int]$Params.rounds
    $hit = $s -and ($s.kind -eq $k)
    $line = { param($i, $kind, $bad, $lost) "VICTIM seed=$i kind=$kind frames=900 bad=$bad lost=$lost p50=16.0 p99=40.0 max=90.0 reason=0x$(if ($lost) { '887a0006' } else { '00000000' })" }
    $v = @(1, 2, 3 | ForEach-Object { & $line $_ 'memory' $(if ($hit -and $s.bad -and $_ -eq 2) { 3 } else { 0 }) $(if ($hit -and $s.lost -and $_ -eq 1) { 1 } else { 0 }) }) + @(& $line 4 'screen' 0 0)
    $pace.victims = $(if ($hit -and $s.silent) { $v[0..2] + 'Segmentation fault' } else { $v })
    if ($n) {
        $c = @{ fault = 'CsfMmuFaults'; badjob = 'CsfCsFatals'; endless = 'TdrCount' }[$k]
        if ($c -and -not ($hit -and $s.toothless)) { $w.trace | Add-Member -NotePropertyName $c -NotePropertyValue ([int]$w.trace.$c + $n) -Force }
        if ($k -eq 'endless') { Add-Event $w 'System' 'Display' 4101 3 @('siegetest'); $w.dumps = @($w.dumps) + "C:\Windows\LiveKernelReports\WATCHDOG\s$($w.trace.TdrCount).dmp 1"; $pace.max = 2300 }
        if ($hit -and $s.everybody) { $w.resetgen++ }
        if ($hit -and $s.still) { $pace.max = $s.still }
        $own = @{ endless = 'ENDLESS ended=1 ms=2100 reason=0x887a0006'; oom = 'OOM rounds=2 most_mb=3968 stop=refused refused=0x8007000e reason=0x00000000' }[$k]
        $pace.attack = (@($own) * $n + "ATTACKS rounds=$n failed=0 killed=0") -join "`n"
        $pace.after = @(& $line 9 'memory' 0 0)
        Set-World $w
    }
    $pace
}

function Invoke-Exe([string]$Exe, [string]$Arg, [int]$Sec, [string]$Dir = '') {
    $f = Invoke-Fault "exe:$Exe"; $w = Get-World; $o = ''; $e = ''
    if ($Exe -eq 'ffmpeg' -and $Arg -notmatch 'md5') {
        $c = @{ '264' = 'h264 (High), yuv420p(tv)'; 'hevc' = 'hevc (Main), yuv420p(tv)'; 'p0' = 'vp9 (Profile 0), yuv420p'; 'av1' = 'av1 (Main), yuv420p'; 'main10' = 'hevc (Main 10), yuv420p10le' }
        $k = @('main10', 'av1', 'hevc', 'p0', '264' | Where-Object { (Split-Path $Arg -Leaf) -match $_ })[0]
        $e = "  Stream #0:0: Video: $($c[$k]), 176x144"
    } elseif ($Exe -eq 'ffmpeg') { $o = 'MD5=0123456789abcdef0123456789abcdef' }
    elseif ($Exe -eq 'isotest' -and $Arg -eq '--state') { $o = "STATE reset_gen=$($w.resetgen) up=1 hung=0" }
    elseif ($Exe -eq 'isotest') {
        if ($w.trace.G610ProcessAs) { $w.trace.CsfMmuFaults++; Set-World $w }     # out of reach is a fault; shared memory is not
        $o = $(if ($w.trace.G610ProcessAs -and -not $w.leaky) { "isotest: Mali-G610: another program's memory should be OUT OF REACH`nPASS: the programs are kept apart" }
               elseif ($w.trace.G610ProcessAs) { "should be OUT OF REACH`n  the second program READ the secret`nFAIL: not what this chip and setting should give" }
               else { 'PASS (as expected, not as desired): the programs share one GPU address space' })
    }
    elseif ($Exe -eq 'm5test') {
        # The reset it asks for: the driver counts it, Windows logs it.
        $w.trace.TdrCount++; Add-Event $w 'System' 'Display' 4101 3 @('dwm'); $w.dumps = @($w.dumps) + "C:\Windows\LiveKernelReports\WATCHDOG\$($w.trace.TdrCount).dmp 1"; Set-World $w
        $o = "csf: reset 1 about 2300 ms later, state 0x1 -> PASS`ncsf: the adapter's ResetGen 0 -> 0: only this device was reset (CsfIsolate 1)"
    }
    [pscustomobject]@{ code = $(if ($f) { 1 } else { 0 }); timedout = $false; out = $o; err = "$e$f" }
}
function Find-Tool([string]$Given, [string]$Name) { $n = $Name -replace '\.exe$'; if ((Get-World).absent -contains $n) { '' } else { $n } }
function Find-Clips { Join-Path $PSScriptRoot 'clips' }
function Find-Edge { 'edge' }
function Find-D3d11 { $d = Join-Path $PSScriptRoot 'd3d11'; if ((Get-World).absent -contains 'd3d11') { '' } else { $d } }

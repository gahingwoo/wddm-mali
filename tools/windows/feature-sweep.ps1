# feature-sweep.ps1 - turns each default-off setting of the display driver on,
# one at a time, runs the test that exists for it, puts it back and goes on.
# Over SSH, as administrator, with somebody logged on at the desktop:
#
#   powershell -ExecutionPolicy Bypass -File C:\mali\feature-sweep.ps1
#   ... -Status        where it is, also after a crash
#   ... -Stop          end now, every setting back
#   ... -Report        write the tables again from state.json
#   ... -Plan          what would run on this board, nothing is changed
#   ... -Only HwCursor,VopGamma     -Skip Displays4
#
# Result: <Out>\report.md (English), report.zh-CN.md, report.json.
# Exit code: 0 no FAIL, 1 a FAIL, 2 could not run, 3 still running.
#
# How a hang is survived. Everything is in <Out>\state.json, written through
# to the disk before each risky step. A scheduled task (SYSTEM, at every start
# of Windows) runs the engine again; the first thing it does is put back the
# values of the item that was open, then it marks that item FAIL and goes on
# with the next one.
#
# A kernel setting is read once, when the adapter starts. So the adapter is
# turned off, the value written, the adapter turned on, and as soon as it has
# started the value is taken out of the registry again: the driver goes on
# with it in memory, but a board that hangs or resets during the test starts
# next time with the default. The value is in the registry only for the
# seconds of the adapter start. No item needs a restart of the board.
#
# The user's own values are written to state.json first and put back exactly
# (a value that was absent is deleted). An item whose values the user already
# has is not touched.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param(
    [string]$Out = 'C:\mali\feature-sweep',
    [string[]]$Only = @(),
    [string[]]$Skip = @(),
    [ValidateRange(60, 100)][int]$MaxTempC = 85,
    [switch]$NoWait,
    [switch]$Status,
    [switch]$Stop,
    [switch]$Report,
    [switch]$Plan,
    [string]$Chip = '',             # -Plan and -Report away from a board
    [string]$Displays = '',         # -Plan away from a board: hdmi,panel,dp
    # Used by the script itself.
    [switch]$Engine, [switch]$Watch
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$script:Task = 'feature-sweep'
$script:DeskTask = 'feature-sweep-desk'
$script:StateFile = Join-Path $Out 'state.json'
$script:Chips = @{ RKCP7402 = 'RK3576'; RKCP6402 = 'RK3566'; RKCP7410 = 'RK3588' }
$script:SvcKey = 'HKLM:\SYSTEM\CurrentControlSet\Services\maliwddm\Parameters'
$script:CounterRx = 'Tdr|Fault|Reset|Fatal|Loss|Failed'
$script:PS = "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe"

# ------------------------------------------------------------------ the items
# set: values written (svc: in the service's key). apply: device = the
# adapter is restarted, none = programs read it when they start.
# own: an existing test sets and restores the values itself. test: what runs.
# needs: hdmi, panel, dp, mon<N>, build<N>. person: what somebody has to
# look at, English and Chinese. info: only reports something. eff: the trace
# value that says the driver took it (0: it did not, the item is not judged).
$script:Items = @(
    @{ name = 'GpuTimestamps'; chips = 'RK3566', 'RK3576'; set = @{ GpuTimestamps = 1 }; apply = 'device'; test = 'quick'; info = $true }
    @{ name = 'WddmProbe 0x2400'; chips = , 'RK3588'; set = @{ WddmProbe = 0x2400 }; svc = $true; apply = 'device'; test = 'quick'; needs = , 'build26100'; wddm = 0x2400
       person = 'Task Manager shows a GPU temperature', '任务管理器里有 GPU 温度' }
    @{ name = 'UmdVideoProcessor'; chips = 'RK3566', 'RK3576', 'RK3588'; set = @{ UmdVideoProcessor = 1 }; own = $true; test = 'vp' }
    @{ name = 'UmdVideo10Bit'; chips = 'RK3576', 'RK3588'; set = @{ UmdVideo10Bit = 1 }; own = $true; test = 'bt:tenbit' }
    @{ name = 'UmdGlPresent'; chips = 'RK3566', 'RK3576', 'RK3588'; set = @{ UmdGlPresent = 1 }; apply = 'none'; test = 'gltri', 'quick' }
    @{ name = 'G52ProcessAs'; chips = 'RK3566', 'RK3576'; set = @{ G52ProcessAs = 1 }; own = $true; test = 'bt:isolation' }
    @{ name = 'G610ProcessAs'; chips = , 'RK3588'; set = @{ G610ProcessAs = 1 }; own = $true; test = 'bt:isolation' }
    @{ name = 'GpuDvfs'; chips = , 'RK3576'; set = @{ GpuDvfs = 1 }; eff = 'GpuDvfs'; apply = 'device'; test = 'quick' }
    @{ name = 'G610Csg 3'; chips = , 'RK3588'; set = @{ G610Csg = 3 }; apply = 'device'; test = 'quick' }
    @{ name = 'G610Vulkan'; chips = , 'RK3588'; set = @{ G610Vulkan = 1 }; eff = 'G610Vulkan'; apply = 'device'; test = 'vk' }
    @{ name = 'MALI_VK_PRESENT=flip'; chips = 'RK3576', 'RK3588'; set = @{}; set3588 = @{ G610Vulkan = 1 }; apply = 'device'; test = 'vkflip' }
    @{ name = 'AfbcScanOut'; chips = , 'RK3588'; set = @{ AfbcScanOut = 1 }; eff = 'Afbc_Setting'; apply = 'device'; test = 'quick' }
    @{ name = 'HwCursor'; chips = 'RK3576', 'RK3588'; set = @{ HwCursor = 1 }; eff = 'Vx_Cursor'; apply = 'device'; test = 'quick'
       person = 'move the pointer over text, a link and a window edge: shape right, no trail, no second pointer', '鼠标移到文字、链接、窗口边缘：形状对，没有拖影，没有第二个指针' }
    @{ name = 'VopGamma'; chips = 'RK3576', 'RK3588'; set = @{ VopGamma = 1 }; eff = 'Vx_Gamma'; apply = 'device'; test = 'quick'
       person = 'Settings, Display, Night light on and off: the screen turns warm and back, no flash, no wrong colours', '设置、显示、夜间模式开和关：屏幕变暖再变回，不闪，颜色不乱' }
    @{ name = 'Hdmi10Bit'; chips = 'RK3576', 'RK3588'; set = @{ Hdmi10Bit = 1 }; apply = 'device'; test = 'quick'; needs = , 'hdmi'; deep = 1
       person = 'a 10-bit monitor: its menu says 10 bit (or 30 bit colour), a grey ramp has no bands', '10 位显示器：菜单里显示 10 位（或 30 位色），灰阶没有色带' }
    @{ name = 'DdcCi'; chips = 'RK3576', 'RK3588'; set = @{ DdcCi = 1 }; info = $true; apply = 'device'; test = 'quick'; needs = , 'hdmi'
       person = 'a monitor with DDC/CI: the brightness slider of Windows (or Twinkle Tray) changes the monitor', '支持 DDC/CI 的显示器：Windows 的亮度条（或 Twinkle Tray）能调显示器亮度' }
    @{ name = 'DisplayOffSignal'; chips = 'RK3576', 'RK3588'; set = @{ DisplayOffSignal = 1 }; eff = 'Sig_Setting'; apply = 'device'; test = 'quick'; needs = , 'hdmi'
       person = 'let the screen turn off (1 minute): the monitor says no signal and sleeps; move the mouse: picture back', '让屏幕关闭（1 分钟）：显示器提示无信号并休眠；动鼠标：画面回来' }
    @{ name = 'HdmiDuplicate'; chips = , 'RK3588'; set = @{ HdmiDuplicate = 1 }; eff = 'Dup_Setting'; apply = 'device'; test = 'quick'; needs = , 'mon2'
       person = 'Win+P, Duplicate: both screens show the same; known: rotation has no effect while duplicated', 'Win+P 选复制：两个屏一样；已知：复制时旋转不生效' }
    @{ name = 'HdmiDuplicate (RK3576)'; chips = , 'RK3576'; set = @{ HdmiDuplicate = 1; HdmiExtend = 1; HdmiHpd = 3 }; eff = 'Dup_Setting'; apply = 'device'; test = 'quick'; needs = 'hdmi', 'panel'
       person = 'Win+P, Duplicate: panel and HDMI show the same', 'Win+P 选复制：小屏和 HDMI 一样' }
    @{ name = 'UsbcDp'; chips = , 'RK3588'; set = @{ UsbcDp = 1 }; eff = 'Dp_Setting'; apply = 'device'; test = 'quick'; needs = , 'dpmon'
       person = 'the USB-C monitor has a picture; with three different monitors all three do', 'USB-C 显示器有画面；三台不同的显示器时三台都有' }
    @{ name = 'UsbcDp (RK3576)'; chips = , 'RK3576'; set = @{ UsbcDp = 1; HdmiExtend = 1 }; eff = 'Dp_Setting'; apply = 'device'; test = 'quick'; needs = 'dpmon', 'hdmi', 'panel'
       person = 'panel, HDMI and USB-C monitor all have a picture', '小屏、HDMI、USB-C 显示器都有画面' }
    @{ name = 'Displays4'; chips = , 'RK3588'; set = @{ Displays4 = 1 }; eff = 'D4_Setting'; apply = 'device'; test = 'quick'; needs = , 'mon4'
       person = 'four screens have a picture (needs the four-display firmware)', '四个屏都有画面（要四屏固件）' }
    @{ name = 'Rk356xVopIrq'; chips = , 'RK3566'; set = @{ Rk356xVopIrq = 1 }; apply = 'device'; test = 'quick' }
    @{ name = 'Rk356xIommu'; chips = , 'RK3566'; set = @{ Rk356xIommu = 1 }; eff = 'R68_Iommu'; apply = 'device'; test = 'quick'; soak = 120 }
    @{ name = 'HdmiAudioJack'; chips = 'RK3576', 'RK3588'; set = @{ HdmiAudioJack = 1 }; never = 'the sheet says not yet: the audio driver''s callback has a blue-screen bug', '表里写先别测：声音驱动的回调有蓝屏错误' }
)

# ------------------------------------------------------------------ small things

function Now { Get-Date -Format 'yyyy-MM-dd HH:mm:ss' }
function Log([string]$t) {
    $l = "$(Now)  $t"
    try { [IO.File]::AppendAllText((Join-Path $Out 'log.txt'), "$l`r`n") } catch { }
    Write-Host $l
}

# Written to a second file, flushed, then renamed: a crash leaves the old or
# the new state, never half of one.
function Save-State($s) {
    $b = (New-Object Text.UTF8Encoding $false).GetBytes((ConvertTo-Json $s -Depth 10))
    $tmp = "$($script:StateFile).tmp"
    $f = New-Object IO.FileStream($tmp, 'Create', 'Write', 'None', 4096, 'WriteThrough')
    try { $f.Write($b, 0, $b.Length); $f.Flush($true) } finally { $f.Close() }
    Move-Item -LiteralPath $tmp -Destination $script:StateFile -Force
}
function Load-State {
    if (-not (Test-Path -LiteralPath $script:StateFile)) { return $null }
    try { ConvertFrom-Json ([IO.File]::ReadAllText($script:StateFile)) } catch { $null }
}

function Invoke-Exe([string]$Exe, [string]$Arg, [int]$Sec) {
    $p = Start-Process -FilePath $Exe -ArgumentList $Arg -PassThru -WindowStyle Hidden
    if (-not $p.WaitForExit($Sec * 1000)) { & taskkill.exe /T /F /PID $p.Id 2>&1 | Out-Null; return -1 }
    $p.ExitCode
}

function Find-Tool([string]$Name) {
    foreach ($d in $PSScriptRoot, 'C:\mali', 'C:\mali\d3d11', 'C:\mali\cltest', 'C:\mali\daily-use') { if ($d -and (Test-Path -LiteralPath (Join-Path $d $Name))) { return (Join-Path $d $Name) } }
    ''
}

# ------------------------------------------------------------------ the board

function Get-MaliDevice {
    foreach ($d in @(Get-PnpDevice -Class Display -ErrorAction SilentlyContinue)) {
        if ($d.InstanceId -match '^ACPI\\(RKCP7402|RKCP6402|RKCP7410)\\') {
            return [pscustomobject]@{ id = $d.InstanceId; chip = $script:Chips[$Matches[1]]; status = "$($d.Status)"; problem = [int]$d.ConfigManagerErrorCode }
        }
    }
}
function Get-DevKey { "HKLM:\SYSTEM\CurrentControlSet\Enum\$($script:Dev)\Device Parameters" }
function Read-Reg([string]$Path, [string]$Name) {
    $k = Get-Item -LiteralPath $Path -ErrorAction SilentlyContinue
    if ($k -and $k.GetValueNames() -contains $Name) { return $k.GetValue($Name) }
    $null
}
function Read-Trace {
    $h = @{}
    $k = Get-Item -LiteralPath "$(Get-DevKey)\maliwddm" -ErrorAction SilentlyContinue
    if ($k) { foreach ($n in $k.GetValueNames()) { $h[$n] = $k.GetValue($n) } }
    $h
}
function Get-TempC { $t = (Read-Trace)['GpuTempMilliC']; if ($null -eq $t) { $null } else { [math]::Round([double]$t / 1000, 1) } }

# The numbers the table compares: every counter of faults, resets and TDRs
# the driver keeps, and where it is.
function Read-Numbers {
    $t = Read-Trace; $h = [ordered]@{}
    foreach ($n in ($t.Keys | Sort-Object)) { if ($n -match $script:CounterRx -and $t[$n] -is [ValueType]) { $h[$n] = [long]$t[$n] } }
    foreach ($n in 'LastStep', 'CrashStep', 'WddmVersion', 'Deep_Setting') { if ($t.ContainsKey($n)) { $h[$n] = $t[$n] } }
    $h['TempC'] = Get-TempC
    $h
}

function Set-Adapter([bool]$On) {
    $c = Invoke-Exe "$env:SystemRoot\System32\pnputil.exe" "/$(if ($On) { 'enable' } else { 'disable' })-device `"$($script:Dev)`"" 90
    $want = $(if ($On) { 'OK' } else { 'Error' })
    for ($i = 0; $i -lt 60; $i++) { $d = Get-MaliDevice; if ($d -and (($On -and $d.status -eq 'OK') -or (-not $On -and $d.problem -eq 22))) { return $true }; Start-Sleep 1 }
    Log "adapter $want not reached (pnputil $c)"
    $false
}

# What is connected: hdmi, panel, dp, and the number of screens.
function Get-Screens {
    $r = @{ hdmi = 0; panel = 0; dp = 0; count = 0 }
    foreach ($m in @(Get-CimInstance -Namespace root\wmi -ClassName WmiMonitorConnectionParams -ErrorAction SilentlyContinue)) {
        $r.count++
        switch ([uint32]$m.VideoOutputTechnology) { 5 { $r.hdmi++ } 10 { $r.dp++ } default { $r.panel++ } }
    }
    $r
}

function Test-Needs($it, $sc, [int]$Build) {
    foreach ($n in @($it.needs)) {
        if (-not $n) { continue }
        if ($n -eq 'hdmi' -and -not $sc.hdmi) { return 'no HDMI monitor connected', '没接 HDMI 显示器' }
        if ($n -eq 'panel' -and -not $sc.panel) { return 'no panel connected', '没接小屏' }
        # A USB-C monitor shows up only once UsbcDp is on: a person has to say it is plugged in.
        if ($n -eq 'dpmon' -and -not ($sc.dp -or (Test-Path -LiteralPath (Join-Path $Out 'usbc-monitor-connected')))) { return "no USB-C monitor known: plug one in and create the empty file $Out\usbc-monitor-connected", "不知道有没有 USB-C 显示器：接上后建一个空文件 $Out\usbc-monitor-connected" }
        if ($n -match '^mon(\d)$' -and $sc.count -lt [int]$Matches[1]) { return "needs $($Matches[1]) screens, $($sc.count) connected", "要 $($Matches[1]) 个屏，现在接了 $($sc.count) 个" }
        if ($n -match '^build(\d+)$' -and $Build -lt [int]$Matches[1]) { return "needs Windows $($Matches[1]) or newer, this is $Build", "要 Windows $($Matches[1]) 以上，现在是 $Build" }
    }
    $null
}

# ------------------------------------------------------------------ the desktop

function Get-DesktopUser { "$((Get-CimInstance Win32_ComputerSystem -ErrorAction SilentlyContinue).UserName)" }

# A command in the logged-on session, its output to $File. Exit code, -1 too
# late, $null nobody logged on.
function Invoke-Desk([string]$Cmd, [int]$Sec, [string]$File) {
    $u = Get-DesktopUser
    if (-not $u) { return $null }
    Remove-Item -LiteralPath "$File.code" -ErrorAction SilentlyContinue
    $a = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\cmd.exe" -Argument "/c ($Cmd) > `"$File`" 2>&1 & call echo %^errorlevel% > `"$File.code`""
    [void](Register-ScheduledTask -TaskName $script:DeskTask -Action $a -Force -Principal (New-ScheduledTaskPrincipal -UserId $u -LogonType Interactive -RunLevel Highest) `
        -Settings (New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Seconds ($Sec + 30))))
    Start-ScheduledTask -TaskName $script:DeskTask
    $code = -1
    for ($i = 0; $i -lt $Sec; $i++) { if (Test-Path -LiteralPath "$File.code") { $code = [int]("$(Get-Content -LiteralPath "$File.code" -TotalCount 1)".Trim()); break }; Start-Sleep 1 }
    if ($code -eq -1) { Stop-ScheduledTask -TaskName $script:DeskTask -ErrorAction SilentlyContinue }
    Unregister-ScheduledTask -TaskName $script:DeskTask -Confirm:$false -ErrorAction SilentlyContinue
    $code
}

# ------------------------------------------------------------------ the tests
# Each returns @{ ok; detail; metrics }. ok $null: could not run (SKIP).

function New-TestResult($ok, [string]$d, $m = @{}) { @{ ok = $ok; detail = $d; metrics = $m } }

# board-test.ps1 with its own journal and report; the numbers of its steps.
function Test-BoardTest([string]$Dir, [string]$Arg, [int]$Sec) {
    $bt = Find-Tool 'board-test.ps1'
    if (-not $bt) { return New-TestResult $null 'board-test.ps1 not found' }
    $o = Join-Path $Dir 'board-test'
    $c = Invoke-Exe $script:PS "-NoProfile -ExecutionPolicy Bypass -File `"$bt`" -Out `"$o`" -AllowBlackScreen $Arg" $Sec
    if ($c -eq -1) { [void](Invoke-Exe $script:PS "-NoProfile -ExecutionPolicy Bypass -File `"$bt`" -Out `"$o`" -Stop" 300) }
    $m = [ordered]@{}; $bad = @()
    $rep = Get-ChildItem -LiteralPath $o -Recurse -Filter 'report.json' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | Select-Object -Last 1
    if ($rep) {
        $j = ConvertFrom-Json ([IO.File]::ReadAllText($rep.FullName))
        foreach ($s in @($j.steps)) {
            if ($s.status -eq 'FAIL') { $bad += "$($s.name): $($s.detail)" }
            if ($s.metrics) { foreach ($p in $s.metrics.PSObject.Properties) { if ($p.Value -is [ValueType]) { $m["$($s.name).$($p.Name)"] = $p.Value } } }
        }
    } elseif ($c -ne 0) { $bad += 'no report.json' }
    if ($c -eq 2) { return New-TestResult $null "board-test could not run ($Arg)" $m }
    if ($c -eq 0 -and -not $bad.Count) { return New-TestResult $true "board-test $Arg" $m }
    New-TestResult $false "board-test $Arg, exit $c$(if ($bad.Count) { ': ' + ($bad -join '; ') })" $m
}

function Test-DeskExe([string]$Dir, [string]$Exe, [string]$Arg, [int]$Sec, [string]$Pre = '') {
    $x = Find-Tool $Exe
    if (-not $x) { return New-TestResult $null "$Exe not found next to this script or in C:\mali" }
    $f = Join-Path $Dir "$([IO.Path]::GetFileNameWithoutExtension($Exe)).txt"
    $c = Invoke-Desk "$Pre`"$x`" $Arg" $Sec $f
    if ($null -eq $c) { return New-TestResult $null 'nobody is logged on at the desktop' }
    if ($c -eq 0) { New-TestResult $true "$Exe $Arg" } else { New-TestResult $false "$Exe $Arg ended with $c$(if ($c -eq -1) { ' (stopped after ' + $Sec + ' s)' }), see $f" }
}

function Invoke-Test([string]$T, [string]$Dir) {
    switch ($T) {
        'quick' { Test-BoardTest $Dir '-Only desktop,pacing,furmark' 1500 }
        'bt:tenbit' { Test-BoardTest $Dir '-Mode tenbit' 1800 }
        'bt:isolation' { Test-BoardTest $Dir '-Mode isolation' 2400 }
        'vp' {
            $v = Find-Tool 'vp-test.ps1'
            if (-not $v) { return New-TestResult $null 'vp-test.ps1 not found' }
            $c = Invoke-Exe $script:PS "-NoProfile -ExecutionPolicy Bypass -File `"$v`" -Out `"$(Join-Path $Dir 'vp-test')`"" 1500
            if ($c -eq 2) { New-TestResult $null 'vp-test could not run' } else { New-TestResult ($c -eq 0) "vp-test exit $c" }
        }
        'gltri' { Test-DeskExe $Dir 'gltri.exe' '' 120 }
        'vk' { Test-DeskExe $Dir 'vkprobe.exe' '' 600 }
        'vkflip' { Test-DeskExe $Dir 'vkprobe.exe' '' 600 'set MALI_VK_PRESENT=flip&& ' }
        'xaml' { Test-DeskExe $Dir 'xamlcalls.exe' 'hw' 300 }
        'cl' { Test-DeskExe $Dir 'cltest.cmd' 'quick' 600 }
        'daily' {
            $d = Find-Tool 'start.ps1'
            if (-not $d) { return New-TestResult $null 'daily-use (start.ps1) not found' }
            $c = Invoke-Exe $script:PS "-NoProfile -ExecutionPolicy Bypass -File `"$d`" -Quick -New" 1800
            New-TestResult ($c -eq 0) "daily-use -Quick exit $c"
        }
        default { New-TestResult $null "no test '$T'" }
    }
}

function Save-Screenshot([string]$Dir) {
    $x = Find-Tool 'scrcap.exe'
    if (-not $x) { return '' }
    $b = Join-Path $Dir 'screen.bmp'
    if ((Invoke-Desk "`"$x`" gdi `"$b`"" 40 (Join-Path $Dir 'scrcap.txt')) -eq 0 -and (Test-Path -LiteralPath $b)) { $b } else { '' }
}

# ------------------------------------------------------------------ settings

function Get-ItemSet($it, [string]$C) {
    $h = @{}
    foreach ($k in @($it.set.Keys)) { $h[$k] = $it.set[$k] }
    if ($C -eq 'RK3588' -and $it.set3588) { foreach ($k in @($it.set3588.Keys)) { $h[$k] = $it.set3588[$k] } }
    $h
}
function Get-SetPath($it) { if ($it.svc) { $script:SvcKey } else { Get-DevKey } }

# Back to what state.json says the user had. Safe to run twice.
function Restore-Saved($saved) {
    $bad = @()
    foreach ($e in @($saved)) {
        if (-not $e) { continue }
        try {
            if ($e.had) { [void](New-ItemProperty -LiteralPath $e.path -Name $e.name -Value ([int]$e.old) -PropertyType DWord -Force) }
            elseif ($null -ne (Read-Reg $e.path $e.name)) { Remove-ItemProperty -LiteralPath $e.path -Name $e.name -Force }
        } catch { $bad += "$($e.name): $($_.Exception.Message)" }
    }
    $bad
}

function Wait-Cool($s) {
    $t = Get-TempC
    if ($null -eq $t -or $t -lt $MaxTempC) { return $true }
    Log "GPU at $t C: waiting to cool"
    Get-Process GpuTest -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    for ($i = 0; $i -lt 60; $i++) { Start-Sleep 10; $t = Get-TempC; if ($t -lt ($MaxTempC - 15)) { return $true } }
    $false
}

# ------------------------------------------------------------------ the engine

function Get-PlanItems([string]$C, $sc, [int]$Build) {
    foreach ($it in $script:Items) {
        if ($it.chips -notcontains $C) { continue }
        $o = [ordered]@{ name = $it.name; status = 'todo'; detail = ''; detail_zh = ''; tests = @($it.test); metrics = @{}; before = $null; after = $null; effective = $null; screenshot = ''; crashed = $false; seconds = 0 }
        if ($it.never) { $o.status = 'SKIP'; $o.detail = $it.never[0]; $o.detail_zh = $it.never[1] }
        elseif (($Only.Count -and $Only -notcontains $it.name) -or $Skip -contains $it.name) { $o.status = 'SKIP'; $o.detail = 'left out on the command line'; $o.detail_zh = '命令行里排除了' }
        else { $n = Test-Needs $it $sc $Build; if ($n) { $o.status = 'SKIP'; $o.detail = $n[0]; $o.detail_zh = $n[1] } }
        [pscustomobject]$o
    }
}

function Measure-Run([string]$Dir, [string[]]$Tests) {
    [void](New-Item -ItemType Directory -Path $Dir -Force)
    $before = Read-Numbers; $m = [ordered]@{}; $fails = @(); $skips = @(); $ran = 0
    foreach ($t in $Tests) {
        Log "  test $t"
        $r = Invoke-Test $t $Dir
        foreach ($k in @($r.metrics.Keys)) { $m[$k] = $r.metrics[$k] }
        if ($null -eq $r.ok) { $skips += $r.detail } elseif ($r.ok) { $ran++ } else { $ran++; $fails += $r.detail }
        $tc = Get-TempC
        if ($null -ne $tc -and $tc -ge $MaxTempC) { $fails += "GPU reached $tc C (limit $MaxTempC)"; break }
    }
    $after = Read-Numbers
    @{ before = $before; after = $after; metrics = $m; fails = $fails; skips = $skips; ran = $ran; shot = (Save-Screenshot $Dir) }
}

# Counters that grew during the item.
function Get-Grown($b, $a) {
    $g = @()
    foreach ($k in @($a.Keys)) { if ($k -match $script:CounterRx -and $null -ne $b[$k] -and [long]$a[$k] -gt [long]$b[$k]) { $g += "$k +$([long]$a[$k] - [long]$b[$k])" } }
    $g
}

function Close-Item($s, $o, [string]$Status, [string]$Detail) {
    $o.status = $Status; $o.detail = $Detail
    $s.current = $null
    Save-State $s
    Log "$($o.name): $Status  $Detail"
}

# First thing after every start: the item that was open goes back.
function Invoke-Recover($s) {
    if (-not $s.current) { return }
    $c = $s.current
    Log "an item was open: $($c.name), phase $($c.phase). Putting its values back."
    $bad = Restore-Saved $c.saved
    $bt = Find-Tool 'board-test.ps1'
    if ($bt -and (Get-ScheduledTask -TaskName 'board-test' -ErrorAction SilentlyContinue)) { [void](Invoke-Exe $script:PS "-NoProfile -ExecutionPolicy Bypass -File `"$bt`" -Out `"$(Join-Path (Join-Path $Out $c.dir) 'board-test')`" -Stop" 300) }
    $vp = Find-Tool 'vp-test.ps1'
    if ($vp -and $c.test -contains 'vp') { [void](Invoke-Exe $script:PS "-NoProfile -ExecutionPolicy Bypass -File `"$vp`" -Out `"$(Join-Path (Join-Path $Out $c.dir) 'vp-test')`" -Restore" 120) }
    $d = Get-MaliDevice
    # The adapter may have started with the value (the reset came during its
    # start), or may still be off: one clean start with the defaults.
    if ($c.phase -in 'off', 'starting' -or ($d -and $d.status -ne 'OK')) { [void](Set-Adapter $false); [void](Set-Adapter $true) }
    $o = @($s.items | Where-Object name -eq $c.name)[0]
    $t = Read-Trace
    if (-not $o) {      # the baseline: the default settings themselves did it
        $s.baseline = @{ before = @{}; after = @{}; metrics = @{}; fails = @("the board reset, hung or crashed with the default settings; LastStep $($t['LastStep']) CrashStep $($t['CrashStep'])"); skips = @(); screenshot = '' }
        $s.current = $null; Save-State $s; return
    }
    $o.crashed = $true
    $dump = @(Get-ChildItem "$env:SystemRoot\Minidump\*.dmp" -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -gt [datetime]$c.at } | ForEach-Object Name)
    Close-Item $s $o 'FAIL' "the board reset, hung or crashed in phase '$($c.phase)'; LastStep $($t['LastStep']) CrashStep $($t['CrashStep'])$(if ($dump.Count) { '; dump ' + ($dump -join ', ') })$(if ($bad.Count) { '; NOT PUT BACK: ' + ($bad -join ', ') })"
}

function Invoke-Item($s, $o) {
    $it = @($script:Items | Where-Object { $_.name -eq $o.name })[0]
    $dir = ($o.name -replace '[^A-Za-z0-9]+', '-')
    $full = Join-Path $Out $dir
    $w = [Diagnostics.Stopwatch]::StartNew()
    if (-not (Wait-Cool $s)) { $s.stopped = "GPU did not cool below $($MaxTempC - 15) C in 10 minutes"; Save-State $s; return }
    $set = Get-ItemSet $it $s.chip; $path = Get-SetPath $it
    $saved = @(foreach ($n in $set.Keys) { $v = Read-Reg $path $n; @{ path = $path; name = $n; had = ($null -ne $v); old = $v; new = $set[$n] } })
    if ($set.Count -and -not @($saved | Where-Object { "$($_.old)" -ne "$($_.new)" }).Count) { $o.detail_zh = '用户已经打开了，没有动'; Close-Item $s $o 'SKIP' 'the user already has it on: not touched'; return }
    $s.current = @{ name = $o.name; dir = $dir; phase = 'armed'; at = (Now); saved = $(if ($it.own) { @() } else { $saved }); test = @($it.test) }
    Save-State $s
    Log "$($o.name): start"
    $ok = $true
    if (-not $it.own) {
        if ($it.apply -eq 'device') {
            $s.current.phase = 'off'; Save-State $s
            [void](Set-Adapter $false)
            foreach ($e in $saved) { [void](New-ItemProperty -LiteralPath $e.path -Name $e.name -Value ([int]$e.new) -PropertyType DWord -Force) }
            $s.current.phase = 'starting'; Save-State $s
            $ok = Set-Adapter $true
            # The driver has read it: out of the registry before anything is tested.
            $bad = Restore-Saved $saved
            $s.current.phase = 'running'; Save-State $s
            if ($bad.Count) { Log "  could not put back: $($bad -join ', ')" }
            if (-not $ok) {
                [void](Set-Adapter $false); $back = Set-Adapter $true
                Close-Item $s $o 'FAIL' "the adapter did not start with it$(if (-not $back) { '; it does not start with the defaults either: restarting the board' })"
                if (-not $back) { Restart-Computer -Force; Start-Sleep 600 }
                return
            }
            Start-Sleep 8      # dwm and the desktop come back
            $t = Read-Trace; $eff = @{}
            foreach ($n in $set.Keys) { if ($t.ContainsKey($n)) { $eff[$n] = $t[$n] } }
            if ($it.wddm) { $eff['WddmVersion'] = $t['WddmVersion'] }
            if ($it.deep) { $eff['Deep_Setting'] = $t['Deep_Setting'] }
            if ($it.eff) { $eff[$it.eff] = $t[$it.eff] }
            $o.effective = $eff
        } else {
            foreach ($e in $saved) { [void](New-ItemProperty -LiteralPath $e.path -Name $e.name -Value ([int]$e.new) -PropertyType DWord -Force) }
            $s.current.phase = 'running'; Save-State $s
        }
    } else { $s.current.phase = 'running'; Save-State $s }

    $r = Measure-Run $full @($it.test)
    if ($it.soak) { Log "  using the desktop for $($it.soak) s before the restart"; Start-Sleep ([int]$it.soak); $r.after = Read-Numbers }
    $o.before = $r.before; $o.after = $r.after; $o.metrics = $r.metrics; $o.screenshot = $r.shot

    # Back: programs' values, then one adapter start with the defaults.
    $s.current.phase = 'restoring'; Save-State $s
    $bad = @(); if (-not $it.own) { $bad = Restore-Saved $saved }
    if (-not $it.own -and $it.apply -eq 'device') { [void](Set-Adapter $false); if (-not (Set-Adapter $true)) { $bad += 'the adapter did not start again' } }
    $o.seconds = [int]$w.Elapsed.TotalSeconds

    $fails = @($r.fails); $grown = @(Get-Grown $r.before $r.after)
    if ($grown.Count) { $fails += "counters grew: $($grown -join ', ')" }
    if ($it.wddm -and [int]$o.effective['WddmVersion'] -ne [int]$it.wddm) { $fails += "WddmVersion is $($o.effective['WddmVersion']), not $($it.wddm): the driver fell back" }
    if ($it.deep -and (([int]$o.effective['Deep_Setting']) -band 15) -ne [int]$it.deep) { $fails += "Deep_Setting $($o.effective['Deep_Setting']): the driver did not take it (monitor without 10 bit?)" }
    if ($bad.Count) { $fails += "NOT PUT BACK: $($bad -join ', ')" }
    if ($fails.Count) { Close-Item $s $o 'FAIL' ($fails -join '; ') }
    elseif ($it.eff -and $o.effective -and $o.effective.ContainsKey($it.eff) -and -not [long]$o.effective[$it.eff]) { $o.detail_zh = "驱动没有采用它（$($it.eff) 是 0）：别的设置、固件或接的屏不允许"; Close-Item $s $o 'SKIP' "the driver did not take it ($($it.eff) is 0): another setting, the firmware or the screens rule it out" }
    elseif (-not $r.ran) { $o.detail_zh = '测试没跑起来'; Close-Item $s $o 'SKIP' "no test ran: $($r.skips -join '; ')" }
    elseif ($it.person) { Close-Item $s $o 'PERSON' "no fault in the automatic part$(if ($r.skips.Count) { '; not run: ' + ($r.skips -join '; ') })" }
    else { Close-Item $s $o 'PASS' "$(@($it.test) -join ', ')$(if ($r.skips.Count) { '; not run: ' + ($r.skips -join '; ') })" }
}

function Invoke-Engine {
    [void](New-Item -ItemType Directory -Path $Out -Force)
    $s = Load-State
    if (-not $s) { throw "no state in $Out" }
    $d = Get-MaliDevice
    if (-not $d) { throw 'no Mali display adapter' }
    $script:Dev = $d.id
    Invoke-Recover $s                       # before anything else
    if ($s.finished -or $s.stopped) { return }
    # The desktop is needed for most tests: wait for the logon after a restart.
    for ($i = 0; $i -lt 60 -and -not (Get-DesktopUser); $i++) { Start-Sleep 5 }
    Start-Process $script:PS -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Watch -Out `"$Out`" -MaxTempC $MaxTempC" -WindowStyle Hidden
    if (-not $s.baseline) {
        Log 'baseline: the default settings'
        $s.current = @{ name = '(baseline)'; dir = 'baseline'; phase = 'baseline'; at = (Now); saved = @(); test = @('quick') }
        Save-State $s
        $r = Measure-Run (Join-Path $Out 'baseline') @('quick', 'xaml')
        $s.baseline = @{ before = $r.before; after = $r.after; metrics = $r.metrics; fails = @($r.fails) + @(Get-Grown $r.before $r.after); skips = @($r.skips); screenshot = $r.shot }
        $s.current = $null; Save-State $s
    }
    foreach ($o in @($s.items)) {
        if ($o.status -ne 'todo') { continue }
        if (Test-Path -LiteralPath (Join-Path $Out 'stop')) { $s.stopped = 'stopped by -Stop or by the temperature watch'; break }
        Invoke-Item $s $o
        if ($s.stopped) { break }
    }
    $s.finished = (Now); Save-State $s
    Write-Reports $s
    Unregister-ScheduledTask -TaskName $script:Task -Confirm:$false -ErrorAction SilentlyContinue
    Log "finished. $Out\report.md"
}

# Beside the engine: at the limit the load is stopped and the sweep ends.
function Invoke-Watch {
    $d = Get-MaliDevice; if (-not $d) { return }
    $script:Dev = $d.id
    while ((Get-ScheduledTask -TaskName $script:Task -ErrorAction SilentlyContinue).State -eq 'Running') {
        $t = Get-TempC
        if ($null -ne $t -and $t -ge $MaxTempC) {
            Log "GPU at $t C, limit $MaxTempC C: stopping the load"
            Get-Process GpuTest, vkprobe, gltri, vdectest, msedge -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
            [IO.File]::WriteAllText((Join-Path $Out 'stop'), "temperature $t")
        }
        Start-Sleep 5
    }
}

# ------------------------------------------------------------------ the report

function Get-Advice($o, $base) {
    $it = @($script:Items | Where-Object { $_.name -eq $o.name })[0]
    switch ($o.status) {
        'FAIL' { return "keep off: $($o.detail)", "保持关闭：$($o.detail)" }
        'SKIP' { return "not tested: $($o.detail)", "没测：$(if ($o.detail_zh) { $o.detail_zh } else { $o.detail })" }
        'todo' { return 'not reached', '没轮到' }
    }
    $slow = @()
    foreach ($k in @($o.metrics.PSObject.Properties.Name)) {
        $a = $o.metrics.$k; $b = $base.metrics.$k
        if ($null -eq $b -or -not $b) { continue }
        if ($k -match 'fps$|score' -and $a -lt 0.95 * $b) { $slow += "$k $b -> $a" }
        if ($k -match 'p99$|max$' -and $a -gt 1.25 * $b -and ($a - $b) -gt 5) { $slow += "$k $b -> $a ms" }
    }
    if ($slow.Count) { return "keep off for now: slower than the default ($($slow -join ', '))", "先保持关闭：比默认慢（$($slow -join '，')）" }
    if ($o.status -eq 'PERSON') { return "can be on by default once a person has confirmed: $($it.person[0])", "人确认之后可以默认打开：$($it.person[1])" }
    if ($it.info) { return 'can be on by default: it only reports something, and no fault in the test', '可以默认打开：它只是上报信息，测试里没有出错' }
    'can be on by default: no TDR, fault or reset, numbers as the default; one run, so repeat before the release', '可以默认打开：没有 TDR、错误、复位，数字和默认一样；只跑了一次，发布前再跑一遍'
}

function Format-Numbers($o, $base) {
    $p = @()
    if ($o.after) { foreach ($k in 'TdrCount', 'CsfMmuFaults', 'T_ScanFaults', 'Wd_GpuLosses') { if ($null -ne $o.after.$k) { $p += "$k +$([long]$o.after.$k - [long]$o.before.$k)" } }
        $p += "LastStep $($o.after.LastStep)"; $p += "WDDM $('{0:x}' -f [int]$o.after.WddmVersion)"; if ($null -ne $o.after.TempC) { $p += "$($o.after.TempC) C" } }
    if ($o.metrics) { foreach ($k in @($o.metrics.PSObject.Properties.Name)) { if ($k -match 'fps$|p99$|max$|score|temp') { $b = $base.metrics.$k; $p += "$k $($o.metrics.$k)$(if ($null -ne $b) { ' (' + $b + ')' })" } } }
    $p -join ', '
}

function Write-Reports($s) {
    $s = ConvertFrom-Json (ConvertTo-Json $s -Depth 10)       # one shape, from memory or from the file
    $zhStatus = @{ PASS = '通过'; FAIL = '失败'; PERSON = '要人看'; SKIP = '没测'; todo = '没轮到' }
    $en = @("# Feature sweep, $($s.chip), driver $($s.driver), Windows $($s.windows)", '', "Started $($s.started), finished $($s.finished). Numbers in brackets are the default settings.$(if ($s.stopped) { ' **Ended early: ' + $s.stopped + '**' })", '',
            '| Setting | Result | Numbers | Recommendation |', '|---|---|---|---|')
    $zh = @("# 功能逐项测试，$($s.chip)，驱动 $($s.driver)，Windows $($s.windows)", '', "开始 $($s.started)，结束 $($s.finished)。括号里是默认设置的数字。$(if ($s.stopped) { ' **提前结束：' + $s.stopped + '**' })", '',
            '| 设置 | 结果 | 数字 | 建议 |', '|---|---|---|---|')
    $rows = @(); $pe = @(); $pz = @()
    foreach ($o in @($s.items)) {
        $a = Get-Advice $o $s.baseline; $n = (Format-Numbers $o $s.baseline) -replace '\|', '/'
        $en += "| $($o.name) | $(if ($o.status -eq 'PERSON') { 'needs a person' } else { $o.status }) | $n | $($a[0] -replace '\|', '/') |"
        $zh += "| $($o.name) | $($zhStatus[$o.status]) | $n | $($a[1] -replace '\|', '/') |"
        $rows += [pscustomobject][ordered]@{ setting = $o.name; result = $o.status; detail = $o.detail; recommendation = $a[0]; recommendation_zh = $a[1]; seconds = $o.seconds; crashed = $o.crashed
            effective = $o.effective; before = $o.before; after = $o.after; metrics = $o.metrics; screenshot = $o.screenshot }
        if ($o.status -eq 'PERSON') { $it = @($script:Items | Where-Object { $_.name -eq $o.name })[0]; $pe += "- [ ] **$($o.name)**: $($it.person[0])"; $pz += "- [ ] **$($o.name)**：$($it.person[1])" }
    }
    if ($pe.Count) {
        $how = ($s.items | Where-Object status -eq 'PERSON' | ForEach-Object { $_.name -replace ' .*', '' }) -join ','
        $en += '', '## For a person, about 5 minutes', '', "Each of these is off again. Set the values by hand ($how; docs/user-settings.md), restart, look, take them out again.", '' ; $en += $pe
        $zh += '', '## 要人看的，大约 5 分钟', '', '这些现在都已经关回去了。手动打开（docs/user-settings.zh-CN.md）、重启、看、再关掉。', ''; $zh += $pz
    }
    if ($s.baseline -and @($s.baseline.fails).Count) { $en += '', "**The default settings themselves had problems: $(@($s.baseline.fails) -join '; ')**"; $zh += '', "**默认设置本身就有问题：$(@($s.baseline.fails) -join '; ')**" }
    $u = New-Object Text.UTF8Encoding $true
    [IO.File]::WriteAllText((Join-Path $Out 'report.md'), ($en -join "`r`n") + "`r`n", $u)
    [IO.File]::WriteAllText((Join-Path $Out 'report.zh-CN.md'), ($zh -join "`r`n") + "`r`n", $u)
    [IO.File]::WriteAllText((Join-Path $Out 'report.json'), (ConvertTo-Json ([pscustomobject][ordered]@{ schema = 1; chip = $s.chip; driver = $s.driver; windows = $s.windows; started = $s.started; finished = $s.finished
        stopped = $s.stopped; baseline = $s.baseline; items = $rows }) -Depth 10), (New-Object Text.UTF8Encoding $false))
    $en -join "`n"
}

# ------------------------------------------------------------------ the command

if ($Watch) { Invoke-Watch; exit 0 }
if ($Engine) {
    try { Invoke-Engine; exit 0 } catch { Log "engine: $($_.Exception.Message) $($_.ScriptStackTrace)"; exit 2 }
}
if ($Report) {
    $s = Load-State; if (-not $s) { Write-Host "no state in $Out"; exit 2 }
    Write-Host (Write-Reports $s); exit 0
}
if ($Plan -and $Chip) {
    $sc = @{ hdmi = 0; panel = 0; dp = 0; count = 0 }
    foreach ($x in ($Displays -split ',' | Where-Object { $_ })) { $sc[$x]++; $sc.count++ }
    Get-PlanItems $Chip $sc 26100 | Format-Table name, status, detail -AutoSize | Out-String -Width 200 | Write-Host
    exit 0
}

$d = Get-MaliDevice
if (-not $d) { Write-Host 'no Mali display adapter'; exit 2 }
$script:Dev = $d.id
$running = "$((Get-ScheduledTask -TaskName $script:Task -ErrorAction SilentlyContinue).State)" -eq 'Running'

if ($Status) {
    $s = Load-State; if (-not $s) { Write-Host "no run in $Out"; exit 2 }
    $s.items | Format-Table name, status, detail -AutoSize | Out-String -Width 200 | Write-Host
    if ($s.current) { Write-Host "open: $($s.current.name), $($s.current.phase)" }
    if ($running) { exit 3 }; exit $(if (@($s.items | Where-Object status -eq 'FAIL').Count) { 1 } else { 0 })
}
if ($Stop) {
    [void](New-Item -ItemType Directory -Path $Out -Force)
    [IO.File]::WriteAllText((Join-Path $Out 'stop'), 'stop')
    Stop-ScheduledTask -TaskName $script:Task -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName $script:Task -Confirm:$false -ErrorAction SilentlyContinue
    Get-Process GpuTest, vkprobe, gltri -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    $s = Load-State
    if ($s) { Invoke-Recover $s; $s.stopped = 'stopped by -Stop'; Save-State $s; [void](Write-Reports $s) }
    Write-Host 'stopped, settings put back'; exit 0
}

$build = [int](Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion').CurrentBuild
if ($Plan) { Get-PlanItems $d.chip (Get-Screens) $build | Format-Table name, status, detail -AutoSize | Out-String -Width 200 | Write-Host; exit 0 }
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Write-Host 'run it as administrator'; exit 2 }
if ($running) { Write-Host 'a sweep is running: -Status or -Stop'; exit 3 }

[void](New-Item -ItemType Directory -Path $Out -Force)
Remove-Item -LiteralPath (Join-Path $Out 'stop') -ErrorAction SilentlyContinue
$s = Load-State
if ($s -and -not $s.finished -and -not $s.stopped) { Write-Host "going on with the run of $($s.started)" }
else {
    if ($s) { Move-Item -LiteralPath $script:StateFile -Destination (Join-Path $Out "state-$(Get-Date -Format 'yyyyMMdd-HHmmss').json") }
    $ver = "$((Get-PnpDeviceProperty -InstanceId $d.id -KeyName DEVPKEY_Device_DriverVersion -ErrorAction SilentlyContinue).Data)"
    $s = [ordered]@{ schema = 1; started = (Now); finished = $null; stopped = $null; chip = $d.chip; device = $d.id; driver = $ver; windows = $build
                     screens = (Get-Screens); current = $null; baseline = $null; items = @(Get-PlanItems $d.chip (Get-Screens) $build) }
    Save-State $s
}
$a = New-ScheduledTaskAction -Execute $script:PS -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Engine -Out `"$Out`" -MaxTempC $MaxTempC"
[void](Register-ScheduledTask -TaskName $script:Task -Action $a -Trigger (New-ScheduledTaskTrigger -AtStartup) -Force -Principal (New-ScheduledTaskPrincipal -UserId 'SYSTEM' -RunLevel Highest) `
    -Settings (New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Hours 12)))
Start-ScheduledTask -TaskName $script:Task
Write-Host "started: $(@($s.items | Where-Object status -eq 'todo').Count) settings. It goes on without this window; -Status shows where it is."
if ($NoWait) { exit 3 }
$seen = 0
while ($true) {
    Start-Sleep 5
    $l = @(Get-Content -LiteralPath (Join-Path $Out 'log.txt') -ErrorAction SilentlyContinue)
    if ($l.Count -gt $seen) { $l[$seen..($l.Count - 1)] | Write-Host; $seen = $l.Count }
    if ("$((Get-ScheduledTask -TaskName $script:Task -ErrorAction SilentlyContinue).State)" -ne 'Running') { break }
}
if (Test-Path -LiteralPath (Join-Path $Out 'report.md')) { Get-Content -LiteralPath (Join-Path $Out 'report.md') -Encoding UTF8 | Write-Host }
$s = Load-State
exit $(if (@($s.items | Where-Object status -eq 'FAIL').Count) { 1 } else { 0 })

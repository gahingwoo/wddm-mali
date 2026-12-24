# board-test.ps1 - one unattended regression test of the display driver on a
# board (docs/BOARD-TEST.md). Ends with a table of PASS, FAIL and SKIP.
#
#   powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1              quick, about 5 minutes
#   powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1 -Mode full
#   ... -Mode isolation -AllowBlackScreen      programs that break the GPU, next to ones that must not notice
#   ... -Mode tenbit -AllowBlackScreen         10-bit video and output
#   ... -Mode d3d11 -AllowBlackScreen          UmdD3D11Fixes 0 against 111, then everything of quick, then a GPU hang
#                               (these three need board-test-more.ps1 next to this file)
#   ... -Status                 the newest run's table, also after a crash
#   ... -Stop                   end a run now, put every setting back
#   ... -Compare old.json[,new.json]
#
# Exit code: 0 no FAIL, 1 a FAIL or a regression, 2 could not run, 3 still running.
#
# How it works. The command starts a scheduled task (SYSTEM, also at every
# start of Windows) and follows it; closing SSH does not end the test. The
# task runs a supervisor, the supervisor runs the engine, the engine runs the
# steps. What needs the desktop runs in the logged-in session, one scheduled
# task per piece. Everything the run knows is in journal.jsonl, written
# through to the disk before each risky operation: after a crash the engine
# reads it back, names the step and the operation, and goes on with the next
# step. Every step of the plan ends with a result: one that never ran is a
# FAIL. Every wait has an end.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param(
    [ValidateSet('quick', 'full', 'isolation', 'tenbit', 'd3d11')][string]$Mode = 'quick',
    [string]$Out = 'C:\mali\board-test',
    [string[]]$Only = @(),          # these steps only (the last two always run)
    [switch]$AllowBlackScreen,      # restart the adapter even when every screen is on it
    [switch]$NoDesktop,             # nobody is logged on: skip what needs the desktop
    [switch]$NoWait,                # start and return; see -Status
    [string]$GpuTest = '',          # GpuTest.exe, ffmpeg.exe, m5test.exe: looked for when empty
    [string]$Ffmpeg = '',
    [string]$M5Test = '',
    [string]$Clips = '',            # a directory of video clips
    [string]$EdgeFlags = '',        # more switches for Edge
    [ValidateRange(1, 50)][int]$Rounds = 3,     # isolation: attacks of each kind
    [switch]$Status,
    [switch]$Stop,
    [string[]]$Compare = @(),
    # Used by the script itself.
    [switch]$Supervise, [switch]$Engine, [string]$Helper = '', [string]$Run = '', [string]$Id = ''
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$script:Schema = 1
$script:TaskName = 'board-test'
$script:EnableTask = 'board-test-enable'
$script:DeskPrefix = 'board-test-desk-'
$script:MaxCrashes = 3
$script:Self = $PSCommandPath
$script:More = Join-Path $PSScriptRoot 'board-test-more.ps1'
$script:Chips = @{ RKCP7402 = 'RK3576'; RKCP6402 = 'RK3566'; RKCP7410 = 'RK3588' }

# ------------------------------------------------------------------ small things

function Pause-Sec([double]$s) { Start-Sleep -Milliseconds ([int]($s * 1000)) }

# Waits for a condition, never longer than $Sec. $false: it did not come true.
function Wait-For([scriptblock]$Cond, [double]$Sec, [double]$Every = 0.5) {
    $w = [Diagnostics.Stopwatch]::StartNew()
    while ($true) {
        if (& $Cond) { return $true }
        if ($w.Elapsed.TotalSeconds -ge $Sec) { return $false }
        Pause-Sec $Every
    }
}

function Now { Get-Date -Format 'yyyy-MM-dd HH:mm:ss' }

function Write-Text([string]$Path, [string]$Text) {
    $tmp = "$Path.tmp"
    [IO.File]::WriteAllText($tmp, $Text, (New-Object Text.UTF8Encoding $false))
    Move-Item -LiteralPath $tmp -Destination $Path -Force
}

function Invoke-Exe([string]$Exe, [string]$Arg, [int]$Sec, [string]$Dir = '') {
    $i = New-Object Diagnostics.ProcessStartInfo
    $i.FileName = $Exe; $i.Arguments = $Arg; $i.UseShellExecute = $false; $i.CreateNoWindow = $true
    $i.RedirectStandardOutput = $true; $i.RedirectStandardError = $true
    if ($Dir) { $i.WorkingDirectory = $Dir }
    $p = New-Object Diagnostics.Process; $p.StartInfo = $i
    [void]$p.Start()
    $o = $p.StandardOutput.ReadToEndAsync(); $e = $p.StandardError.ReadToEndAsync()
    $late = -not $p.WaitForExit($Sec * 1000)
    if ($late) { Stop-Tree $p.Id; [void]$p.WaitForExit(5000) }
    # A grandchild can keep the pipes open: do not wait for it for ever.
    $r = [ordered]@{ code = $(if ($late) { -1 } else { $p.ExitCode }); timedout = $late; out = ''; err = '' }
    if ($o.Wait(5000)) { $r.out = $o.Result }
    if ($e.Wait(5000)) { $r.err = $e.Result }
    [pscustomobject]$r
}

function Stop-Tree([int]$ProcId) {
    if ($env:OS -eq 'Windows_NT') { & taskkill.exe /T /F /PID $ProcId 2>&1 | Out-Null }
    else { Stop-Process -Id $ProcId -Force -ErrorAction SilentlyContinue }
}

# ------------------------------------------------------------------ the journal

# One JSON object a line, flushed to the disk before this returns.
function Add-Journal([string]$Ev, [hashtable]$Data = @{}) {
    $o = [ordered]@{ ev = $Ev; at = (Now) }
    foreach ($k in $Data.Keys) { $o[$k] = $Data[$k] }
    # The newline goes first too: a line torn by a crash must not eat this one.
    $b = [Text.Encoding]::UTF8.GetBytes("`n" + (ConvertTo-Json ([pscustomobject]$o) -Depth 8 -Compress) + "`n")
    $f = New-Object IO.FileStream((Join-Path $script:RunDir 'journal.jsonl'), 'Append', 'Write', 'ReadWrite', 4096, 'WriteThrough')
    try { $f.Write($b, 0, $b.Length); $f.Flush($true) } finally { $f.Close() }
}

function Read-Journal([string]$Dir) {
    $p = Join-Path $Dir 'journal.jsonl'
    if (-not (Test-Path -LiteralPath $p)) { return }
    $f = New-Object IO.FileStream($p, 'Open', 'Read', 'ReadWrite')
    try { $t = (New-Object IO.StreamReader($f, [Text.Encoding]::UTF8)).ReadToEnd() } finally { $f.Close() }
    foreach ($l in $t.Replace("`0", '') -split "`n") {
        if ($l.Trim().Length -lt 2) { continue }
        try { ConvertFrom-Json $l } catch { }      # the line a crash tore
    }
}

# What the journal says: the only state a run has.
function Get-RunState([string]$Dir) {
    $s = @{ start = $null; results = [ordered]@{}; open = $null; marks = @(); settings = @{}; topology = 0
            adapterOff = $false; crashes = 0; boot = $null; bootSeen = 0; ended = $null; killed = $null; cursor = $null; awake = $false; live = $false }
    foreach ($e in @(Read-Journal $Dir)) {
        switch ($e.ev) {
            'start' { $s.start = $e; $s.cursor = $e.cursor; $s.boot = $e.boot }
            'boot' { if ($s.boot -ne $e.boot) { $s.bootSeen++ }; $s.boot = $e.boot }
            'begin' { $s.open = $e; $s.marks = @(); $s.killed = $null }
            'mark' { $s.marks += $e.text }
            'killed' { $s.killed = $e.why }
            'result' { $s.results[$e.name] = $e; $s.open = $null; $s.killed = $null; if ($e.crashed) { $s.crashes++ }; if ($e.cursor) { $s.cursor = $e.cursor } }
            'setting' { $k = "$($e.path)|$($e.name)"; if (-not $s.settings.ContainsKey($k)) { $s.settings[$k] = $e } }
            'restored' { $s.settings.Remove("$($e.path)|$($e.name)") }
            'topology' { $s.topology = [int]$e.id }
            'live' { $s.live = [bool]$e.on }
            'adapter' { $s.adapterOff = -not $e.on }
            'end' { $s.ended = $e }
        }
    }
    $s
}

function Get-JournalSize([string]$Dir) { [IO.FileInfo]::new((Join-Path $Dir 'journal.jsonl')).Length }
function Set-Mark([string]$Text) { Add-Journal 'mark' @{ text = $Text } }

# ------------------------------------------------------------------ the board
# Everything below up to "the health check" touches Windows or the hardware;
# tests/board-test replaces these functions.

function Get-MaliDevice {
    foreach ($d in @(Get-PnpDevice -Class Display -PresentOnly -ErrorAction SilentlyContinue)) {
        if ($d.InstanceId -match '^ACPI\\(RKCP7402|RKCP6402|RKCP7410)\\') {
            return [pscustomobject]@{ id = $d.InstanceId; chip = $script:Chips[$Matches[1]]; name = $d.FriendlyName
                                      status = "$($d.Status)"; problem = [int]$d.ConfigManagerErrorCode }
        }
    }
}

function Test-Device([string]$HwId) {
    @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like "ACPI\$HwId\*" -and "$($_.Status)" -eq 'OK' }).Count -gt 0
}

function Get-DriverInfo([string]$DevId) {
    $r = [ordered]@{ version = ''; date = ''; inf = '' }
    foreach ($p in @(Get-PnpDeviceProperty -InstanceId $DevId -KeyName DEVPKEY_Device_DriverVersion, DEVPKEY_Device_DriverDate, DEVPKEY_Device_DriverInfPath -ErrorAction SilentlyContinue)) {
        if ($p.KeyName -like '*Version') { $r.version = "$($p.Data)" }
        elseif ($p.KeyName -like '*Date') { $r.date = "$(([datetime]$p.Data).ToString('yyyy-MM-dd'))" }
        else { $r.inf = "$($p.Data)" }
    }
    [pscustomobject]$r
}

function Get-WindowsInfo {
    $v = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
    "$($v.CurrentBuild).$($v.UBR) $($v.DisplayVersion)"
}

function Get-DeviceKey([string]$DevId) { "HKLM:\SYSTEM\CurrentControlSet\Enum\$DevId\Device Parameters" }
$script:ServiceKey = 'HKLM:\SYSTEM\CurrentControlSet\Services\maliwddm\Parameters'
$script:ServiceSettings = @('WddmProbe', 'WddmProbeKeep', 'WddmProbeCaps', 'Wddm2Shape', 'Wddm2Budget', 'Wddm2LocalBudget', 'Wddm2PowerDdis',
    'Wddm2RotOffset', 'Wddm2AcquireHandle', 'GpuMmuPtSegment', 'PagingMarker', 'ProbeWatchdog', 'ProbeUart', 'ProbeUartBase', 'ProbeJournalMax')

# The driver's trace values (docs/SETTINGS.md), as a hashtable.
function Read-Trace([string]$DevId) {
    $h = @{}
    $k = Get-Item -LiteralPath "$(Get-DeviceKey $DevId)\maliwddm" -ErrorAction SilentlyContinue
    if ($k) { foreach ($n in $k.GetValueNames()) { $h[$n] = $k.GetValue($n) } }
    $h
}

function Read-RegValue([string]$Path, [string]$Name) {
    $k = Get-Item -LiteralPath $Path -ErrorAction SilentlyContinue
    if ($k -and $k.GetValueNames() -contains $Name) { return $k.GetValue($Name) }
    return $null
}
function Write-RegDword([string]$Path, [string]$Name, $Value) { [void](New-ItemProperty -LiteralPath $Path -Name $Name -Value $Value -PropertyType DWord -Force) }
function Remove-RegValue([string]$Path, [string]$Name) { Remove-ItemProperty -LiteralPath $Path -Name $Name -Force -ErrorAction Stop }

# Every driver setting that is set: DWORDs in Device Parameters and the
# service's own list.
function Read-Settings([string]$DevId) {
    $p = Get-DeviceKey $DevId
    $k = Get-Item -LiteralPath $p -ErrorAction SilentlyContinue
    if ($k) { foreach ($n in ($k.GetValueNames() | Sort-Object)) { if ($n -and $k.GetValueKind($n) -eq 'DWord') { [pscustomobject]@{ path = $p; name = $n; value = $k.GetValue($n) } } } }
    foreach ($n in $script:ServiceSettings) {
        $v = Read-RegValue $script:ServiceKey $n
        if ($null -ne $v) { [pscustomobject]@{ path = $script:ServiceKey; name = $n; value = $v } }
    }
}

# Turns the adapter off or on and waits until Windows says so. '' is success.
function Set-AdapterState([string]$DevId, [bool]$On) {
    $r = Invoke-Exe 'pnputil.exe' "/$(if ($On) { 'enable' } else { 'disable' })-device `"$DevId`"" 90
    if ($r.timedout) { return "pnputil did not return in 90 s" }
    if ($r.code -ne 0) { return "pnputil answered $($r.code)$(if ($r.code -eq 3010) { ' (needs a restart)' })" }
    if ($On) { $ok = Wait-For { (Get-MaliDevice).status -eq 'OK' } 40 }
    else { $ok = Wait-For { (Get-MaliDevice).problem -eq 22 } 20 }
    if ($ok) { return '' }
    $d = Get-MaliDevice
    "the device is '$($d.status)', problem $($d.problem)"
}

# The safety net: turns the adapter on in 90 s and at every start of
# Windows, whatever happens to this script.
function Set-EnableTask([string]$DevId) {
    $a = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\pnputil.exe" -Argument "/enable-device `"$DevId`""
    $t = @((New-ScheduledTaskTrigger -Once -At (Get-Date).AddSeconds(90)), (New-ScheduledTaskTrigger -AtStartup))
    $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable
    [void](Register-ScheduledTask -TaskName $script:EnableTask -Action $a -Trigger $t -Settings $s -Force `
        -Principal (New-ScheduledTaskPrincipal -UserId 'S-1-5-18' -RunLevel Highest))
    if ("$((Get-ScheduledTask -TaskName $script:EnableTask -ErrorAction SilentlyContinue).State)" -notin 'Ready', 'Running') { throw 'the task that turns the adapter back on could not be made' }
}
function Remove-EnableTask { Unregister-ScheduledTask -TaskName $script:EnableTask -Confirm:$false -ErrorAction SilentlyContinue }

# Counts starts of Windows; does not depend on the clock (boards without an
# RTC battery start in the past).
function Get-BootId {
    $b = Read-RegValue 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Memory Management\PrefetchParameters' 'BootId'
    if ($null -ne $b) { return "$b" }
    "$((Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('yyyy-MM-dd HH:mm:ss'))"
}

function Get-DwmIds { @(Get-Process dwm -ErrorAction SilentlyContinue | Where-Object SessionId -ne 0 | ForEach-Object { $_.Id } | Sort-Object) }

function Get-DumpNames {
    foreach ($d in 'LiveKernelReports', 'Minidump') {
        Get-ChildItem -LiteralPath "$env:SystemRoot\$d" -Recurse -File -Filter *.dmp -ErrorAction SilentlyContinue | ForEach-Object { "$($_.FullName) $($_.LastWriteTime.ToString('yyyyMMddHHmmss'))" }
    }
    $m = Get-Item "$env:SystemRoot\MEMORY.DMP" -ErrorAction SilentlyContinue
    if ($m) { "$($m.FullName) $($m.LastWriteTime.ToString('yyyyMMddHHmmss'))" }
}

# Event logs are read by record number, not by time: the clock may jump.
function Get-LogHead([string]$Log) {
    $e = Get-WinEvent -LogName $Log -MaxEvents 1
    [long]$e.RecordId
}
# Events after a record. "None" is an empty list; not being able to read throws.
function Get-LogEvents([string]$Log, [long]$After) {
    try { $l = @(Get-WinEvent -LogName $Log -FilterXPath "*[System[EventRecordID > $After]]" -Oldest) }
    catch { if ($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*') { return }; throw }
    foreach ($e in $l) {
        [pscustomobject]@{ log = $Log; record = [long]$e.RecordId; id = [int]$e.Id; provider = $e.ProviderName; level = [int]$e.Level
            at = $e.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss'); data = @($e.Properties | ForEach-Object { "$($_.Value)" })
            text = ("$($e.Message)" -split "`r?`n")[0] }
    }
}
$script:Markers = @{ Application = 'board-test-app'; System = 'board-test-sys' }
function Write-LogMarker([string]$Log, [string]$Text) {
    & eventcreate.exe /L $Log /T INFORMATION /ID 900 /SO $script:Markers[$Log] /D $Text 2>&1 | Out-Null
    if ($LASTEXITCODE) { throw "cannot write to the $Log log" }
}
function Remove-LogMarkers {
    foreach ($l in $script:Markers.Keys) { Remove-Item "HKLM:\SYSTEM\CurrentControlSet\Services\EventLog\$l\$($script:Markers[$l])" -ErrorAction SilentlyContinue }
}

# The user whose desktop is on the screen: owner of explorer.exe.
function Get-DesktopUser {
    foreach ($p in @(Get-CimInstance Win32_Process -Filter "Name='explorer.exe'" -ErrorAction SilentlyContinue)) {
        if ($p.SessionId -eq 0) { continue }
        $o = Invoke-CimMethod -InputObject $p -MethodName GetOwner -ErrorAction SilentlyContinue
        if ($o -and $o.User) { return "$($o.Domain)\$($o.User)" }
    }
}

# Runs one piece of work (a Desk-* function) in the desktop session and gives
# back what it wrote, or an object with .error. Ends when the work's process
# is gone too, not only when an answer comes.
$script:DeskNo = 0
function Start-Desk([string]$Kind, $Params, [int]$Sec, [string]$No) {
    $u = Get-DesktopUser
    if (-not $u) { throw 'nobody is logged on' }
    $d = Join-Path $script:RunDir 'desk'
    Write-Text "$d\$No.in.json" (ConvertTo-Json ([pscustomobject]$Params) -Depth 6)
    # conhost --headless: a console program would wait for Windows Terminal.
    $a = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\conhost.exe" -Argument ("--headless $env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe " +
        "-NoProfile -ExecutionPolicy Bypass -File `"$($script:RunDir)\board-test.ps1`" -Helper $Kind -Run `"$($script:RunDir)`" -Id $No")
    $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::FromSeconds($Sec))
    [void](Register-ScheduledTask -TaskName "$($script:DeskPrefix)$No" -Action $a -Settings $s -Force -Principal (New-ScheduledTaskPrincipal -UserId $u -LogonType Interactive -RunLevel Limited))
    Start-ScheduledTask -TaskName "$($script:DeskPrefix)$No"
}
function Invoke-Desk([string]$Kind, $Params = @{}, [int]$Sec = 60) {
    $script:DeskNo++
    $no = "$PID-$($script:DeskNo)"; $task = "$($script:DeskPrefix)$no"; $ans = Join-Path $script:RunDir "desk\$no.out.json"
    try {
        Start-Desk $Kind $Params ($Sec + 30) $no
        $w = [Diagnostics.Stopwatch]::StartNew(); $gone = 0
        while (-not (Test-Path -LiteralPath $ans)) {
            if ($w.Elapsed.TotalSeconds -gt $Sec) { return [pscustomobject]@{ error = "'$Kind' gave no answer in $Sec s" } }
            if ($w.Elapsed.TotalSeconds -gt 5 -and "$((Get-ScheduledTask -TaskName $task).State)" -ne 'Running') { $gone++ } else { $gone = 0 }
            if ($gone -gt 6) { return [pscustomobject]@{ error = "'$Kind' ended without an answer (task result 0x$('{0:x}' -f (Get-ScheduledTaskInfo -TaskName $task).LastTaskResult))" } }
            Pause-Sec 0.5
        }
        return ConvertFrom-Json ([IO.File]::ReadAllText($ans))
    } catch { return [pscustomobject]@{ error = "'$Kind': $($_.Exception.Message)" } }
    finally {
        # Stopping a task ends what it started too (GpuTest): let it finish.
        if (Test-Path -LiteralPath $ans) { [void](Wait-For { "$((Get-ScheduledTask -TaskName $task -ErrorAction SilentlyContinue).State)" -ne 'Running' } 8) }
        Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.CommandLine -like "*-Helper*-Id $no*" } | ForEach-Object { Stop-Tree $_.ProcessId }
        Stop-ScheduledTask -TaskName $task -ErrorAction SilentlyContinue
        Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue
    }
}

# Keeps the screen on for the whole run. Started again when it is gone.
function Start-Awake {
    if ("$((Get-ScheduledTask -TaskName "$($script:DeskPrefix)awake" -ErrorAction SilentlyContinue).State)" -eq 'Running') { return }
    Start-Desk 'awake' @{} 14400 'awake'
    Pause-Sec 3
}
function Stop-Desk {
    Get-ScheduledTask -TaskName "$($script:DeskPrefix)*" -ErrorAction SilentlyContinue | ForEach-Object {
        Stop-ScheduledTask -InputObject $_ -ErrorAction SilentlyContinue
        Unregister-ScheduledTask -InputObject $_ -Confirm:$false -ErrorAction SilentlyContinue
    }
    # Stopping a task ends conhost, not always what runs in it.
    Get-CimInstance Win32_Process -Filter "Name='powershell.exe' or Name='msedge.exe'" -ErrorAction SilentlyContinue |
        Where-Object { $_.CommandLine -like '*board-test*' -and ($_.CommandLine -like "*-Helper*" -or $_.Name -eq 'msedge.exe') } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    Stop-Load
}
function Stop-Load { Get-Process GpuTest, siegetest, isotest -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue }
function Test-Load { [bool](Get-Process GpuTest -ErrorAction SilentlyContinue) }

function Register-Engine([string]$Dir) {
    $a = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -Argument (Get-SelfArguments $Dir '-Supervise')
    $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero)
    [void](Register-ScheduledTask -TaskName $script:TaskName -Action $a -Trigger (New-ScheduledTaskTrigger -AtStartup) -Settings $s -Force `
        -Principal (New-ScheduledTaskPrincipal -UserId 'S-1-5-18' -RunLevel Highest))
    Start-ScheduledTask -TaskName $script:TaskName
}
function Get-SelfArguments([string]$Dir, [string]$What) { "-NoProfile -ExecutionPolicy Bypass -File `"$Dir\board-test.ps1`" $What -Run `"$Dir`"" }
function Unregister-Engine { Unregister-ScheduledTask -TaskName $script:TaskName -Confirm:$false -ErrorAction SilentlyContinue }
function Stop-EngineTask {
    Stop-ScheduledTask -TaskName $script:TaskName -ErrorAction SilentlyContinue
    # The supervisor first, or it starts another engine.
    foreach ($w in '-Supervise', '-Engine') {
        Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.CommandLine -like "*board-test.ps1*$w -Run*" } | ForEach-Object { Stop-Tree $_.ProcessId }
    }
}
function Test-EngineRunning { "$((Get-ScheduledTask -TaskName $script:TaskName -ErrorAction SilentlyContinue).State)" -eq 'Running' }
function Start-EngineProcess { Start-Process "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -ArgumentList (Get-SelfArguments $script:RunDir '-Engine') -PassThru -WindowStyle Hidden }

# ------------------------------------------------------------------ the health check

# Counters that must not move; the driver sets them back to 0 when the
# adapter starts.
$script:Counters = @('TdrCount', 'TdrDesktopResets', 'CsfResetsFull', 'CsfResetsGroup', 'CsfResetsEngine', 'CsfJobsFailed', 'CsfJobsTimedOut',
    'CsfMmuFaults', 'CsfCsFatals', 'CsfResetFailures', 'JobsFailed', 'T_ScanFaults')

function Read-Counters {
    $t = Read-Trace $script:Dev; $h = [ordered]@{}
    foreach ($c in $script:Counters) { if ($t.ContainsKey($c)) { $h[$c] = [long]$t[$c] } }
    [pscustomobject]$h
}

# What one event means: @{kind; text; app}, or nothing.
function Get-EventMeaning($e) {
    $d = @($e.data); $m = $null
    switch -Regex ("$($e.log)/$($e.provider)") {
        '^Application/Application Error$' { if ($e.id -eq 1000) { $m = @{ kind = 'appcrash'; app = "$($d[0])"; text = "$($d[0]) crashed in $($d[3]) (0x$("$($d[6])" -replace '^0x'))" } } }
        '^Application/Application Hang$' { if ($e.id -eq 1002) { $m = @{ kind = 'apphang'; app = "$($d[0])"; text = "$($d[0]) stopped responding" } } }
        '^Application/Windows Error Reporting$' { if ("$($d[2])" -eq 'LiveKernelEvent') { $m = @{ kind = 'livedump'; text = "LiveKernelEvent $($d[5])" } } }
        '^Application/Desktop Window Manager$' { if ($e.id -eq 9009 -or $e.level -in 1, 2, 3) { $m = @{ kind = 'dwm'; text = "Desktop Window Manager event $($e.id): $($e.text)" } } }
        '^System/Display$' { if ($e.level -in 1, 2, 3) { $m = @{ kind = 'tdr'; text = "Display event $($e.id): $($e.text)" } } }
        '^System/Microsoft-Windows-DxgKrnl' { if ($e.level -in 1, 2) { $m = @{ kind = 'tdr'; text = "DxgKrnl event $($e.id): $($e.text)" } } }
        '^System/Microsoft-Windows-WER-SystemErrorReporting$' { if ($e.id -eq 1001) { $m = @{ kind = 'bugcheck'; text = "blue screen $($d[0])" } } }
        '^System/Microsoft-Windows-Kernel-Power$' {
            if ($e.id -eq 41) {
                $c = [long]0; [void][long]::TryParse("$($d[0])", [ref]$c)
                $m = @{ kind = 'restart'; text = $(if ($c) { 'restart after blue screen 0x{0:X}' -f $c } else { 'restart without a blue screen (reset, power or a hang)' }) }
            }
        }
        '^System/EventLog$' { if ($e.id -eq 6008) { $m = @{ kind = 'restart'; text = 'the last shutdown was unexpected' } } }
        '^System/User32$' { if ($e.id -eq 1074) { $m = @{ kind = 'restart'; text = "restart asked for by $($d[0])" } } }
        '^System/Microsoft-Windows-WHEA-Logger$' { if ($e.level -in 1, 2) { $m = @{ kind = 'whea'; text = "hardware error (WHEA event $($e.id))" } } }
    }
    if ($m) { return $m }
    if ($e.level -in 1, 2) { return @{ kind = 'note'; text = "$($e.log) $($e.provider) $($e.id): $($e.text)" } }
}

function New-Cursor {
    [pscustomobject]@{ System = (Get-LogHead 'System'); Application = (Get-LogHead 'Application'); dumps = @(Get-DumpNames); dwm = @(Get-DwmIds)
        counters = (Read-Counters); boot = (Get-BootId) }
}

# Everything that went wrong since the cursor, as a list of {kind, text}.
# Not being able to look is a finding too. Moves the cursor.
function Get-Health {
    $c = $script:Cursor; $bad = @()
    $boot = Get-BootId; $sameBoot = $boot -eq "$($c.boot)"
    foreach ($l in 'System', 'Application') {
        try {
            $last = [long]$c.$l
            if ((Get-LogHead $l) -lt $last) { $bad += @{ kind = 'blind'; text = "the $l log was cleared" }; $last = 0 }
            $ev = @(Get-LogEvents $l $last)
            if ($last -and $ev.Count -and $ev[0].record -gt $last + 1) { $bad += @{ kind = 'blind'; text = "the $l log lost events (too small)" } }
            foreach ($e in $ev) { $m = Get-EventMeaning $e; if ($m) { $bad += $m }; $c.$l = $e.record }
        } catch { $bad += @{ kind = 'blind'; text = "the $l log could not be read: $($_.Exception.Message)" } }
    }
    $d = @(Get-DumpNames); $had = @($c.dumps)
    foreach ($n in $d) { if ($had -notcontains $n) { $bad += @{ kind = $(if ($n -match 'LiveKernelReports') { 'livedump' } else { 'dump' }); text = "new dump $(($n -split ' \d+$')[0])" } } }
    $c.dumps = $d
    $w = @(Get-DwmIds)
    if ($sameBoot) { foreach ($i in @($c.dwm)) { if ($w -notcontains $i) { $bad += @{ kind = 'dwm'; text = "dwm.exe $i is gone (now $(if ($w.Count) { $w -join ', ' } else { 'none' }))" } } } }
    $c.dwm = $w
    $n = Read-Counters
    foreach ($k in $script:Counters) {
        if ($null -eq $n.$k) { continue }
        $was = [long]0
        if ($sameBoot -and $null -ne $c.counters.$k -and [long]$c.counters.$k -le [long]$n.$k) { $was = [long]$c.counters.$k }
        if ([long]$n.$k -ne $was) { $bad += @{ kind = 'reset'; text = "$k +$([long]$n.$k - $was)" } }
    }
    $c.counters = $n
    $c.boot = $boot
    $bad | ForEach-Object { [pscustomobject]$_ }
}
# ------------------------------------------------------------------ putting things back

# Written down first, then set. Put back after the step; with -Hold at the
# end of the run, after a crash or with -Stop.
function Set-TestSetting([string]$Path, [string]$Name, $Value, [switch]$Hold) {
    $old = Read-RegValue $Path $Name
    Add-Journal 'setting' @{ path = $Path; name = $Name; had = ($null -ne $old); old = $old; new = $Value; hold = [bool]$Hold }
    Write-RegDword $Path $Name $Value
}

# Adapter on, settings and display arrangement as they were. Returns what
# could not be put back.
function Restore-All([switch]$Held) {
    $s = Get-RunState $script:RunDir; $bad = @()
    if ($s.adapterOff -or $((Get-MaliDevice).problem) -eq 22) {
        $r = Set-AdapterState $script:Dev $true
        if ($r) { $bad += "the adapter is still off: $r" }
        else { Add-Journal 'adapter' @{ on = $true }; Remove-EnableTask }
    }
    foreach ($e in @($s.settings.Values)) {
        if ($e.hold -and -not $Held) { continue }
        try {
            if ($e.had) { Write-RegDword $e.path $e.name $e.old } elseif ($null -ne (Read-RegValue $e.path $e.name)) { Remove-RegValue $e.path $e.name }
            $v = Read-RegValue $e.path $e.name
            if ("$v" -ne "$(if ($e.had) { $e.old })") { throw "it reads $v" }
            Add-Journal 'restored' @{ path = $e.path; name = $e.name }
        } catch { $bad += "$($e.name): $($_.Exception.Message)" }
    }
    if ($s.topology) {
        $r = Invoke-Desk 'settopology' @{ id = $s.topology } 40
        if ($r.error -or $r.code) { $bad += "display arrangement: $($r.error)$($r.code)" } else { Add-Journal 'topology' @{ id = 0 } }
    }
    , $bad
}

# ------------------------------------------------------------------ the steps

function New-Result([string]$Status, [string]$Detail, $Metrics = @{}, $Evidence = @()) { @{ status = $Status; detail = $Detail; metrics = $Metrics; evidence = @($Evidence); expect = @(); apps = @() } }
function Pass([string]$d, $m = @{}, $e = @()) { New-Result 'PASS' $d $m $e }
function Fail([string]$d, $m = @{}, $e = @()) { New-Result 'FAIL' $d $m $e }
function Skip([string]$d) { New-Result 'SKIP' $d }

# name, seconds it may take, full mode only, desktop needed, always runs,
# mode (board-test-more.ps1): in this mode only
$script:Steps = @(
    @{ name = 'adapter'; limit = 60 }
    @{ name = 'desktop'; limit = 120; desk = $true }
    @{ name = 'pacing'; limit = 150; desk = $true }
    @{ name = 'furmark'; limit = 900; desk = $true }
    @{ name = 'webgl'; limit = 300; desk = $true }
    @{ name = 'decode-h264'; limit = 600; desk = $true }
    @{ name = 'decode-hevc'; limit = 600; desk = $true }
    @{ name = 'decode-vp9'; limit = 600; desk = $true }
    @{ name = 'decode-av1'; limit = 600; desk = $true }
    @{ name = 'decode-10bit'; limit = 900; desk = $true }
    @{ name = 'displays'; limit = 300; desk = $true; full = $true }
    @{ name = 'restart'; limit = 2400 }
    @{ name = 'hang'; limit = 300; full = $true }
    @{ name = 'settings'; limit = 120; final = $true }
    @{ name = 'logs'; limit = 240; final = $true }
)

function Get-Plan([string]$M, [string[]]$Names) {
    foreach ($n in $Names) { if ($script:Steps.name -notcontains $n) { throw "no step '$n'. Steps: $($script:Steps.name -join ', ')" } }
    $more = $M -notin 'quick', 'full'
    foreach ($s in $script:Steps) {
        if ($s.mode -and $s.mode -notcontains $M) { if ($Names -contains $s.name) { throw "step '$($s.name)' needs -Mode $($s.mode -join ' or ')" }; continue }
        if (-not $s.final) {
            if ($Names.Count) { if ($Names -notcontains $s.name) { continue } }
            elseif ($M -eq 'd3d11') { if ($s.full) { continue } }
            elseif ($more) { if (-not $s.mode -and $s.name -notin 'adapter', 'desktop') { continue } }
            elseif ($s.full -and $M -ne 'full') { continue }
        }
        [pscustomobject]@{ name = $s.name; limit = $s.limit + [int]$s.each * $Rounds }
    }
}

function Test-Full { $script:Cfg.mode -eq 'full' }
function Read-Setting([string]$Name, $Default) { $v = Read-RegValue (Get-DeviceKey $script:Dev) $Name; if ($null -eq $v) { $Default } else { $v } }

function Step-adapter {
    $d = Get-MaliDevice
    if (-not $d) { return Fail 'the Mali is gone from Device Manager' }
    if ($d.status -ne 'OK') { return Fail "$($d.name): '$($d.status)', problem $($d.problem)" }
    $t = Read-Trace $d.id
    $e = @(foreach ($n in 'Started', 'GpuUp', 'WddmVersion', 'Build') { "$n=$($t[$n])" })
    if ($t['Started'] -ne 1) { return Fail 'the driver has not finished starting (Started)' @{} $e }
    if ($t['GpuUp'] -ne 1) { return Fail ('the display works but the GPU did not start (GpuUp 0x{0:X8})' -f [int]$t['GpuUp']) @{} $e }
    if (-not $t.ContainsKey('TdrCount')) { return Fail 'the driver has no TdrCount: GPU resets would go unseen' @{} $e }
    Pass "$($d.name), WDDM $(Format-Wddm $t['WddmVersion'])" @{} $e
}

function Get-Screens { Invoke-Desk 'screens' @{} 40 }

function Step-desktop {
    $r = Get-Screens
    if ($r.error) { return Fail $r.error }
    if ($r.locked) { return Fail 'the desktop is locked: turn on automatic logon' }
    $s = @($r.screens)
    if (-not $s.Count) { return Fail 'no active screen' }
    $e = @($s | ForEach-Object { "$($_.width)x$($_.height) at $($_.hz) Hz on $($_.adapter)" })
    if (-not @($s | Where-Object mali).Count) { return Fail 'no active screen is on the Mali' @{} $e }
    if (-not $r.composed) { return Fail 'DWM is not composing' @{} $e }
    Pass "$($s.Count) screen(s): $($e -join '; ')" @{ screens = $s.Count } $e
}

# Limits are wide on purpose: they catch a broken desktop. A slower one is
# what -Compare is for.
function Test-Pace($r, [double]$MinShare, [double]$MaxP99, [double]$MaxStill = 1500) {
    if ($r.error) { return $r.error }
    if ($r.errors) { return "DwmFlush failed $($r.errors) times" }
    if ($r.fps -gt 1.5 * $r.hz) { return "DwmFlush did not wait ($($r.fps) a second): is the screen off?" }
    if ($r.fps -lt $MinShare * $r.hz) { return "$($r.fps) frames a second on a $($r.hz) Hz screen" }
    if ($r.p99 -gt $MaxP99) { return "1 % of the frames took more than $($r.p99) ms" }
    if ($r.max -gt $MaxStill) { return "the desktop stood still for $($r.max) ms" }
    ''
}
function Get-PaceMetrics($r) { $m = [ordered]@{}; foreach ($k in 'fps', 'p50', 'p95', 'p99', 'max', 'over40', 'over60', 'over100') { if ($null -ne $r.$k) { $m[$k] = $r.$k } }; $m }
function Format-Pace($r) { "$($r.fps) fps, p99 $($r.p99) ms, longest $($r.max) ms" }

function Step-pacing {
    $n = $(if (Test-Full) { 30 } else { 10 })
    $r = Invoke-Desk 'pace' @{ seconds = $n } ($n + 60)
    $w = Test-Pace $r 0.8 50
    if ($w) { return Fail $w (Get-PaceMetrics $r) }
    Pass (Format-Pace $r) (Get-PaceMetrics $r)
}

function Step-furmark {
    if (-not $script:Cfg.gputest) { return Skip 'GpuTest.exe not found (-GpuTest)' }
    $runs = $(if (Test-Full) { 3 } else { 1 }); $sec = $(if (Test-Full) { 40 } else { 30 })
    $all = @(); $e = @()
    for ($i = 1; $i -le $runs; $i++) {
        Set-Mark "run $i of $runs"
        $r = Invoke-Desk 'furmark' @{ exe = $script:Cfg.gputest; seconds = $sec } ($sec + 90)
        if ($r.error) { return Fail "run ${i}: $($r.error)" @{} $e }
        $e += "run ${i}: $($r.row); $(Format-Pace $r)"
        if ("$($r.row)" -match 'GDI Generic|Microsoft Basic') { return Fail "run ${i} was not drawn by the Mali" @{} $e }
        if (-not $r.score) { return Fail "run ${i}: GpuTest wrote no score" @{} $e }
        $w = Test-Pace $r 0.4 120
        if ($w) { return Fail "desktop under FurMark, run ${i}: $w" (Get-PaceMetrics $r) $e }
        $all += $r
    }
    $m = [ordered]@{ score = [math]::Round(($all | Measure-Object score -Average).Average, 1) }
    foreach ($k in 'fps', 'p50', 'p95', 'p99') { $m[$k] = [math]::Round(($all | Measure-Object $k -Average).Average, 1) }
    foreach ($k in 'max') { $m[$k] = ($all | Measure-Object $k -Maximum).Maximum }
    foreach ($k in 'over40', 'over60', 'over100') { $m[$k] = ($all | Measure-Object $k -Sum).Sum }
    $t = Read-Trace $script:Dev
    if ($t['GpuTempMilliC']) { $m['gpu_temp'] = [math]::Round([double]$t['GpuTempMilliC'] / 1000, 1) }
    Pass "score $($m.score); desktop $($m.fps) fps, p99 $($m.p99) ms, longest $($m.max) ms" $m $e
}

function Step-webgl {
    if (-not $script:Cfg.edge) { return Skip 'Microsoft Edge is not installed' }
    $r = Invoke-Desk 'webgl' @{ exe = $script:Cfg.edge; flags = $script:Cfg.edgeflags; hold = $(if (Test-Full) { 60 } else { 5 }) } $(if (Test-Full) { 180 } else { 120 })
    if ($r.error) { return Fail $r.error }
    $e = @("$($r.title)")
    if ("$($r.title)" -notmatch '^OK n=\d+ bad=(\d+) fps=([\d.]+) err=(\d+) renderer=(.*)$') { return Fail "the page said: $($r.title)" @{} $e }
    $bad = [int]$Matches[1]; $fps = [double]$Matches[2]; $err = [int]$Matches[3]; $ren = $Matches[4]; $m = @{ fps = $fps }
    if ($r.ms) { $m['edge_ms'] = [int]$r.ms }      # from Edge's start to the page's first two seconds
    if ($ren -notmatch 'Mali') { return Fail "WebGL is not on the Mali: $ren" $m $e }
    if ($bad) { return Fail "$bad of 65536 pixels have the wrong position (gl_FragCoord)" $m $e }
    if ($err) { return Fail "GL error $err" $m $e }
    if ($fps -lt 5) { return Fail "$fps frames a second" $m $e }
    Pass "pixel positions right, $fps fps" $m $e
}

# Codec and bit depth of every clip, once.
$script:ClipList = $null
function Get-ClipList {
    if ($null -ne $script:ClipList) { return $script:ClipList }
    $l = @()
    if ($script:Cfg.clips) {
        foreach ($f in @(Get-ChildItem -LiteralPath $script:Cfg.clips -File | Sort-Object Name)) {
            if ($f.Extension -notin '.264', '.h264', '.265', '.hevc', '.ivf', '.obu', '.mp4', '.mkv', '.webm') { continue }
            $p = Invoke-Exe $script:Cfg.ffmpeg "-hide_banner -nostdin -i `"$($f.FullName)`"" 30
            if ("$($p.err)" -match 'Video: (h264|hevc|vp9|av1)\b[^\r\n]*?yuv420p(10le)?') { $l += [pscustomobject]@{ name = $f.Name; path = $f.FullName; codec = $Matches[1]; ten = [bool]$Matches[2] } }
        }
    }
    $script:ClipList = $l
    $l
}

function Step-decode([string]$Codec, [bool]$Ten) {
    $chip = $script:Cfg.chip; $what = $(if ($Ten) { '10-bit video' } else { $Codec })
    if ($chip -eq 'RK3566') { return Skip 'no hardware decode on the RK3566' }
    if (-not $script:Cfg.ffmpeg) { return Skip 'ffmpeg.exe not found (-Ffmpeg)' }
    if ((Read-Setting 'UmdVideo' 2) -notin 2, 3) { return Skip 'hardware decode is off (UmdVideo)' }
    if ($Ten -and (Read-Setting 'UmdVideo10Bit' 0) -ne 1) { return Skip 'off by default (UmdVideo10Bit)' }
    $clips = @(Get-ClipList | Where-Object { $_.ten -eq $Ten -and ($Ten -or $_.codec -eq $Codec) })
    if (-not $clips.Count) { return Skip "no $what clip$(if (-not $script:Cfg.clips) { ' (-Clips)' })" }
    $bits = [int](Read-Setting 'UmdVideoCodecs' 0); if ($bits -eq 0 -or $bits -gt 15) { $bits = 15 }
    $bit = @{ h264 = 1; hevc = 2; vp9 = 4; av1 = 8 }
    $e = @(); $good = 0; $skipped = @(); $ms = 0
    foreach ($c in $clips) {
        if (-not ($bits -band $bit[$c.codec])) { $skipped += "$($c.name) (UmdVideoCodecs)"; continue }
        $dev = $(if ($chip -eq 'RK3576') { 'RKCP0383' } elseif ($c.codec -eq 'av1') { 'RKCP0981' } else { 'RKCP0381' })
        if (-not (Test-Device $dev)) { $skipped += "$($c.name) (no decoder device ACPI\$dev)"; continue }
        if ($chip -eq 'RK3588' -and $c.codec -eq 'av1' -and (Read-Setting 'UmdVideoAv1' 1) -ne 1) { $skipped += "$($c.name) (UmdVideoAv1)"; continue }
        Set-Mark $c.name
        $f = $(if ($Ten) { 'p010le' } else { 'nv12' })
        $sw = Invoke-Exe $script:Cfg.ffmpeg "-hide_banner -nostdin -loglevel error -i `"$($c.path)`" -an -pix_fmt $f -f md5 -" 180
        if ("$($sw.out)" -notmatch 'MD5=([0-9a-f]{32})') { $skipped += "$($c.name) (this ffmpeg cannot decode it in software)"; continue }
        $want = $Matches[1]
        # hwdownload takes GPU frames only, so a silent fall back to software
        # is an error here and not a match. libdav1d would ignore -hwaccel.
        $dec = $(if ($c.codec -eq 'av1') { '-c:v av1 ' } else { '' })
        $hw = Invoke-Desk 'exec' @{ exe = $script:Cfg.ffmpeg; seconds = 180
            arg = "-hide_banner -nostdin -loglevel verbose -hwaccel d3d11va -hwaccel_output_format d3d11 $dec-i `"$($c.path)`" -an -vf hwdownload,format=$f -f md5 -" } 210
        $got = $(if ("$($hw.out)" -match 'MD5=([0-9a-f]{32})') { $Matches[1] } else { 'none' })
        $why = (@("$($hw.err)" -split "`r?`n" | Where-Object { $_ -match 'Failed setup|hwaccel init|Error|Invalid|Impossible|Using device' } | Select-Object -Last 3) -join ' | ')
        $e += "$($c.name): hardware $got, software $want, $($hw.ms) ms $why"
        if ($hw.error) { return Fail "$($c.name): $($hw.error)" @{} $e }
        if ($hw.timedout) { return Fail "$($c.name): the decoder did not finish in 180 s" @{} $e }
        if ($got -eq 'none' -or $want -eq 'd41d8cd98f00b204e9800998ecf8427e') { return Fail "$($c.name): no hardware decode (ffmpeg answered $($hw.code))" @{} $e }
        if ($got -ne $want) { return Fail "$($c.name): the pictures differ from software decode" @{} $e }
        $good++; $ms += [int]$hw.ms
    }
    if (-not $good) { return Skip "not run: $($skipped -join ', ')" }
    Pass "$good clip(s) match software decode$(if ($skipped.Count) { "; not run: $($skipped -join ', ')" })" @{ decode_ms = $ms } $e
}
function Step-decode-h264 { Step-decode 'h264' $false }
function Step-decode-hevc { Step-decode 'hevc' $false }
function Step-decode-vp9 { Step-decode 'vp9' $false }
function Step-decode-av1 { Step-decode 'av1' $false }
function Step-decode-10bit { Step-decode '' $true }

function Step-displays {
    $r = Get-Screens
    if ($r.error) { return Fail $r.error }
    if ($r.connected -lt 2) { return Skip 'one screen connected' }
    if (-not $r.topology) { return Skip 'the display arrangement is not one that can be put back' }
    $dup = [int](Read-Setting 'HdmiDuplicate' 0) -ge 1
    $e = @(); $done = @()
    Add-Journal 'topology' @{ id = $r.topology }
    foreach ($t in @(@{ n = 'Extend'; id = 4 }, @{ n = 'Duplicate'; id = 2 })) {
        if ($t.id -eq 2 -and -not $dup) { $e += 'Duplicate: not offered (HdmiDuplicate)'; continue }
        Set-Mark $t.n
        $a = Invoke-Desk 'settopology' @{ id = $t.id } 40
        if ($a.error) { return Fail "$($t.n): $($a.error)" @{} $e }
        if ($a.code) { return Fail "$($t.n): Windows refused it ($($a.code))" @{} $e }
        if ($a.active -lt 2) { return Fail "$($t.n): $($a.active) screen(s) on" @{} $e }
        $p = Invoke-Desk 'pace' @{ seconds = 5 } 60
        $w = Test-Pace $p 0.5 120
        $e += "$($t.n): $($a.active) screens, $(Format-Pace $p)"
        if ($w) { return Fail "$($t.n): $w" @{} $e }
        $done += $t.n
    }
    Pass "$($done -join ' and ') with $($r.connected) screens connected" @{} $e
}

function Step-restart {
    $s = Get-Screens
    $safe = -not $s.error -and @($s.screens | Where-Object { -not $_.mali -and -not $_.virtual }).Count -gt 0
    if ($s.error -and -not $script:Cfg.black) { return Skip "cannot tell which screens would go dark: $($s.error) (-AllowBlackScreen)" }
    if (-not $safe -and -not $script:Cfg.black) { return Skip 'every screen is on the Mali and would go dark (-AllowBlackScreen)' }
    $n = $(if (Test-Full) { 10 } else { 2 }); $load = (Test-Full) -and $script:Cfg.gputest -and $script:User
    $wddm = (Read-Trace $script:Dev)['WddmVersion']; $e = @(); $t = @()
    $dwm = @(Get-DwmIds)
    for ($i = 1; $i -le $n; $i++) {
        if ($load -and -not (Test-Load)) {
            $l = Invoke-Desk 'load' @{ exe = $script:Cfg.gputest; seconds = 600 } 40
            if ($l.error) { return Fail "round ${i}: FurMark did not start: $($l.error)" @{} $e }
        }
        # Resets of this round so far: the counters start again below.
        $h = @(Get-Health); $script:Found += $h
        Set-EnableTask $script:Dev
        Set-Mark "round $i of ${n}: turning the adapter off$(if ($load) { ' under FurMark' })"
        Add-Journal 'adapter' @{ on = $false }
        $r = Set-AdapterState $script:Dev $false
        if ($r) { return Fail "round ${i}: the adapter did not stop: $r" @{} $e }
        Pause-Sec 2
        Set-Mark "round $i of ${n}: turning the adapter on"
        $w = [Diagnostics.Stopwatch]::StartNew()
        $r = Set-AdapterState $script:Dev $true
        if ($r) { return Fail "round ${i}: the adapter did not start: $r" @{} $e }
        $t += $w.Elapsed.TotalMilliseconds
        Add-Journal 'adapter' @{ on = $true }
        Remove-EnableTask
        Set-Mark "round $i of ${n}: the adapter runs again"
        if (-not (Wait-For { $x = Read-Trace $script:Dev; $x['GpuUp'] -eq 1 -and $x['WddmVersion'] -eq $wddm } 15)) {
            $x = Read-Trace $script:Dev
            return Fail "round ${i}: GpuUp $($x['GpuUp']), WDDM $(Format-Wddm $x['WddmVersion']) (was $(Format-Wddm $wddm))" @{} $e
        }
        Pause-Sec 4
        # Counted from the zero of this start.
        $script:Cursor.counters = [pscustomobject]@{}
        $now = @(Get-DwmIds)
        $lost = @($dwm | Where-Object { $now -notcontains $_ })
        $e += "round ${i}: on again after $([int]$t[-1]) ms$(if ($lost.Count) { ', dwm.exe was replaced' })"
        $dwm = $now
    }
    Stop-Load
    if ($script:User) {
        $p = Invoke-Desk 'pace' @{ seconds = 5 } 60
        $w = Test-Pace $p 0.5 120
        if ($w) { return Fail "after $n restarts: $w" @{} $e }
        $a = Get-Screens
        if (-not $s.error -and ($a.error -or @($a.screens).Count -ne @($s.screens).Count)) { return Fail "after $n restarts: $(@($a.screens).Count) screen(s), $(@($s.screens).Count) before $($a.error)" @{} $e }
    }
    $r = Pass "$n rounds$(if ($load) { ' under FurMark' })" @{ start_ms = [int](($t | Measure-Object -Average).Average) } $e
    # The benchmark may die when its GPU goes away. Nothing else may.
    $r.apps = @('GpuTest.exe')
    $r
}

function Step-hang {
    if (-not $script:Cfg.m5test) { return Skip 'm5test.exe not found (-M5Test)' }
    # The G52 (RK3576, RK3566): G52HangTest makes the driver's own timeout
    # 10 s so that Windows' TDR comes first. It is read when the adapter
    # starts, so the adapter is turned off and on; the driver keeps the 10 s
    # until its next start, the setting itself is put back with the others.
    $g52 = $script:Cfg.chip -ne 'RK3588'; $isoName = $(if ($g52) { 'G52Isolate' } else { 'CsfIsolate' })
    $iso = $(if ($g52) { (Read-Setting 'G52Isolate' 0) -eq 1 } else { (Read-Setting 'CsfIsolate' 1) -ne 0 })
    Set-TestSetting (Get-DeviceKey $script:Dev) $(if ($g52) { 'G52HangTest' } else { 'CsfHangTest' }) 1
    $was = 0
    if ($g52) {
        Set-Mark 'turning the adapter off and on for G52HangTest'
        Add-Journal 'adapter' @{ on = $false }
        $r = Set-AdapterState $script:Dev $false
        if ($r) { return Fail "the adapter did not stop: $r" }
        Pause-Sec 2
        $r = Set-AdapterState $script:Dev $true
        if ($r) { return Fail "the adapter did not start: $r" }
        Add-Journal 'adapter' @{ on = $true }
        Remove-EnableTask
        if (-not (Wait-For { (Read-Trace $script:Dev)['GpuUp'] -eq 1 } 15)) { return Fail 'the GPU is not up after the adapter was turned on' }
        Pause-Sec 4
        $was = [int](Read-Trace $script:Dev)['G52Isolated']
    }
    Set-Mark 'a job that never ends is on the GPU'
    $r = Invoke-Exe $script:Cfg.m5test $(if ($g52) { 'hang' } else { 'csf hangdev' }) 60
    $e = @("$($r.out)" -split "`r?`n" | Where-Object { $_ })
    if ($r.timedout) { return Fail 'the GPU did not come back in 60 s' @{} $e }
    if ("$($r.out)" -notmatch 'reset \d+ about (\d+) ms later.*PASS') { return Fail "no reset seen (m5test answered $($r.code))" @{} $e }
    $ms = [int]$Matches[1]; $only = "$($r.out)" -match 'only this device was reset'
    # The G52: only this device = the trace value G52Isolated went up.
    if ($g52) { $only = [int](Read-Trace $script:Dev)['G52Isolated'] -gt $was }
    $bad = $(if ($iso -and -not $only) { "every program lost its GPU work although $isoName is 1" }
             elseif ($script:User) { Pause-Sec 3; $w = Test-Pace (Invoke-Desk 'pace' @{ seconds = 5 } 60) 0.5 120; if ($w) { "afterwards: $w" } })
    $x = $(if ($bad) { Fail $bad @{} $e } else { Pass "recovered after $ms ms$(if ($only) { ', other programs untouched' })" @{ recover_ms = $ms } $e })
    $x.expect = @('tdr', 'livedump', 'reset')
    $x
}

function Step-settings {
    $was = @($script:State.start.settings); $now = @(Read-Settings $script:Dev); $diff = @(); $e = @()
    $key = { param($s) "$($s.path)|$($s.name)" }
    foreach ($w in $was) {
        if (-not $w) { continue }
        $n = @($now | Where-Object { (& $key $_) -eq (& $key $w) })
        if ($n.Count -and "$($n[0].value)" -eq "$($w.value)") { continue }
        $diff += $w.name; $e += "$($w.name) was $($w.value), is $(if ($n.Count) { $n[0].value } else { 'gone' })"
        Write-RegDword $w.path $w.name $w.value
    }
    foreach ($n in $now) {
        if (@($was | Where-Object { $_ -and (& $key $_) -eq (& $key $n) }).Count) { continue }
        $diff += $n.name; $e += "$($n.name) was not set, is $($n.value)"
        Remove-RegValue $n.path $n.name
    }
    if (-not $diff.Count) { return Pass "$(@($was | Where-Object { $_ }).Count) settings as before the test" }
    $left = @(Read-Settings $script:Dev | ForEach-Object { "$(& $key $_)=$($_.value)" }); $want = @($was | Where-Object { $_ } | ForEach-Object { "$(& $key $_)=$($_.value)" })
    $ok = -not (Compare-Object @($left + '') @($want + ''))
    # Nothing in this script leaves one changed: the driver or another
    # program did it (a WddmProbe that fell back deletes itself).
    Fail "changed during the test: $($diff -join ', '); $(if ($ok) { 'put back' } else { 'could NOT be put back' })" @{} $e
}

function Step-logs {
    # The driver writes some values every 30 s, and WerFault takes its time.
    Pause-Sec 35
    $late = @(Get-Health)
    $hung = @('hang', 'd11-hang', 'iso-endless', 'as-endless' | Where-Object { $script:State.results[$_] -and $script:State.results[$_].status -eq 'PASS' }).Count -gt 0
    $all = @(); $exp = 0; $e = @()
    foreach ($r in $script:State.results.Values) { foreach ($f in @($r.findings)) { if (-not $f) { continue }; if ($f.kind -eq 'note') { $e += "other error, $($r.name): $($f.text)" } elseif ($f.expected) { $exp++ } else { $all += [pscustomobject]@{ kind = $f.kind; text = "$($r.name): $($f.text)" } } } }
    foreach ($f in $late) { if ($f.kind -eq 'note') { $e += "other error: $($f.text)" } elseif ($hung -and $f.kind -in 'tdr', 'livedump') { $exp++ } else { $all += [pscustomobject]@{ kind = $f.kind; text = "after the steps: $($f.text)" } } }
    # The marks written at the start must be there, or the search saw nothing.
    foreach ($l in 'System', 'Application') {
        $seen = $false
        try { $seen = @(Get-LogEvents $l ([long]$script:State.start.heads.$l) | Where-Object { $_.provider -eq $script:Markers[$l] }).Count -gt 0 } catch { }
        if (-not $seen) { $all += [pscustomobject]@{ kind = 'blind'; text = "the $l log does not hold this test's own mark: it cannot be trusted" } }
    }
    if ($null -eq (Read-Counters).TdrCount) { $all += [pscustomobject]@{ kind = 'blind'; text = 'the driver has no TdrCount' } }
    if ($script:State.bootSeen) { $all += [pscustomobject]@{ kind = 'restart'; text = "Windows restarted $($script:State.bootSeen) time(s)" } }
    $more = $(if ($e.Count) { "; $($e.Count) other error(s) in the logs, see result.txt" })
    $e = @($all | ForEach-Object { $_.text }) + $e
    if (-not $all.Count) { return Pass "no crash, reset, dump or restart$(if ($exp) { " but the $exp a step causes on purpose" })$more" @{} $e }
    $g = @($all | Group-Object kind | ForEach-Object { "$($_.Name) $($_.Count)" })
    Fail "$($all.Count) finding(s): $($g -join ', ')$more" @{} $e
}

# ------------------------------------------------------------------ the engine

function Format-Wddm($v) { if ($null -eq $v) { return '?' }; '{0}.{1}' -f ([int]$v -shr 12), (([int]$v -shr 8) -band 15) }

function Open-Run([string]$Dir) {
    $script:RunDir = $Dir
    $script:State = Get-RunState $Dir
    if (-not $script:State.start) { throw "no journal in $Dir" }
    $script:Cfg = $script:State.start.config
    $script:Dev = $script:Cfg.device
    $script:Cursor = $script:State.cursor
    $script:Found = @()
}

function Save-StepResult([string]$Name, $r, $Findings, [double]$Sec, [bool]$Crashed = $false) {
    $f = @(foreach ($x in @($Findings)) {
        if ($x) { [pscustomobject]@{ kind = $x.kind; text = $x.text; expected = [bool]($r.expect -contains $x.kind -or ($x.app -and $r.apps -contains $x.app)) } }
    })
    # Reports of a blue screen can come minutes after the restart. This step
    # did not restart Windows, so they are not its own.
    if ($script:State.bootSeen -and -not $Crashed) {
        foreach ($x in $f) { if ($x.kind -in 'bugcheck', 'restart', 'dump') { $x.expected = $true; $x.text += ' (from the restart before)' } }
    }
    if ($Name -ne 'logs') {
        $bad = @($f | Where-Object { -not $_.expected -and $_.kind -ne 'note' })
        if ($bad.Count) {
            $t = $bad[0].text + $(if ($bad.Count -gt 1) { " and $($bad.Count - 1) more" })
            $r.detail = $(if ($r.status -eq 'FAIL') { "$($r.detail) ($t)" } else { "$t [the step itself: $($r.status), $($r.detail)]" })
            $r.status = 'FAIL'
        }
    }
    Add-Journal 'result' @{ name = $Name; status = $r.status; detail = $r.detail; metrics = [pscustomobject]$r.metrics; evidence = @($r.evidence)
        findings = $f; seconds = [math]::Round($Sec, 1); crashed = $Crashed; cursor = $script:Cursor }
    $script:State = Get-RunState $script:RunDir
}

# The step that was under way when the engine, or Windows, went down.
function Complete-Interrupted {
    $o = $script:State.open; $boot = Get-BootId
    $reboot = $boot -ne "$($script:State.boot)"
    if ($reboot) {
        $new = { @(Get-LogEvents 'System' ([long]$script:Cursor.System) | ForEach-Object { Get-EventMeaning $_ } | ForEach-Object { "$($_.kind) $($_.text)" }) }
        [void](Wait-For { @(& $new) -match '^restart' } 90 3)
        if (@(& $new) -match 'after blue screen') { [void](Wait-For { @(& $new) -match '^bugcheck' } 60 3) }
    }
    $was = "$($script:State.boot)"
    Add-Journal 'boot' @{ boot = $boot; was = $was }
    if (-not $o) { return }
    $where = $(if ($script:State.marks.Count) { ", at: $($script:State.marks[-1])" })
    if ($reboot) { $d = "Windows went down during this step$where" }
    elseif ($script:State.killed) { $d = "$($script:State.killed)$where" }
    else { $d = "the test's process ended during this step$where" }
    $left = Restore-All -Held
    if ($left.Count) { $d += "; not put back: $($left -join '; ')" }
    $h = @(Get-Health)
    Save-StepResult $o.name (Fail $d @{} @($script:State.marks)) $h 0 $true
}

function Invoke-Engine([string]$Dir) {
    Open-Run $Dir
    if ($script:State.ended) { return }
    Stop-Desk
    Complete-Interrupted
    $script:State = Get-RunState $Dir
    $script:User = $null
    if ($script:Cfg.desktop) {
        if (-not (Wait-For { [bool](Get-DesktopUser) } 240 2)) { Add-Journal 'note' @{ text = 'nobody logged on in 240 s' } }
        else {
            $script:User = Get-DesktopUser
            if ($script:State.bootSeen) { Pause-Sec 20 }      # let the desktop come up
        }
    }
    # A new dwm.exe after a restart of Windows is not a crash of the old one.
    $script:Cursor.dwm = @(Get-DwmIds)
    foreach ($p in @($script:State.start.plan)) {
        if ($script:State.results[$p.name]) { continue }
        $def = $script:Steps | Where-Object { $_.name -eq $p.name }
        Add-Journal 'begin' @{ name = $p.name; limit = $p.limit }
        $script:Found = @(); $w = [Diagnostics.Stopwatch]::StartNew()
        try {
            if ($script:State.crashes -ge $script:MaxCrashes -and -not $def.final) { $r = Fail "not run: $($script:State.crashes) steps before it crashed" }
            elseif ($def.desk -and -not $script:Cfg.desktop) { $r = Skip 'no desktop (-NoDesktop)' }
            elseif ($def.desk -and -not $script:User) { $r = Fail 'not run: nobody is logged on (turn on automatic logon)' }
            else {
                if ($script:User) { Start-Awake }
                $r = & "Step-$($p.name)"
                if (-not $r -or $r.status -notin 'PASS', 'FAIL', 'SKIP') { $r = Fail 'the step gave no result' }
            }
        } catch { $r = Fail "error in the test: $($_.Exception.Message)" @{} @("$($_.ScriptStackTrace)") }
        try {
            $left = Restore-All
            if ($left.Count) { $r.status = 'FAIL'; $r.detail += "; not put back: $($left -join '; ')" }
        } catch { $r.status = 'FAIL'; $r.detail += "; putting things back failed: $($_.Exception.Message)" }
        if (-not $def.final) { Pause-Sec 3; if ($p.name -in 'restart', 'hang', 'd11-hang') { Pause-Sec 8 } }
        $h = @(); if ($p.name -ne 'logs') { $h = @(Get-Health) }
        Save-StepResult $p.name $r ($script:Found + $h) $w.Elapsed.TotalSeconds
    }
    Complete-Run
}

function Complete-Run {
    $left = Restore-All -Held
    if ($left.Count) { Add-Journal 'note' @{ text = "not put back: $($left -join '; ')" } }
    Stop-Desk
    Remove-LogMarkers
    $res = New-Report $script:RunDir
    Write-Text (Join-Path $script:RunDir 'result.json') (ConvertTo-Json $res -Depth 8)
    Write-Text (Join-Path $script:RunDir 'result.txt') ((Format-Report $res -Long) -join "`r`n")
    Remove-Item -LiteralPath (Join-Path $script:RunDir 'desk') -Recurse -Force -ErrorAction SilentlyContinue
    Add-Journal 'end' @{ result = $res.result }
    Unregister-Engine
}

# Runs the engine until the run has ended. Ends it when a step takes longer
# than it may; the next engine then writes that step down as failed.
function Invoke-Supervisor([string]$Dir) {
    $script:RunDir = $Dir; $idle = 0
    while (-not (Get-RunState $Dir).ended) {
        $had = (Get-RunState $Dir).results.Count
        $p = Start-EngineProcess
        $open = ''; $w = [Diagnostics.Stopwatch]::StartNew(); $size = -1
        while (-not $p.HasExited) {
            # Cheap: this runs while the steps measure.
            Pause-Sec 2
            if ($size -ne (Get-JournalSize $Dir)) { $size = Get-JournalSize $Dir; $s = Get-RunState $Dir }
            $o = $(if ($s.open) { $s.open.name } else { '' })
            if ($o -ne $open) { $open = $o; $w.Restart() }
            # Outside a step: starting up (waits for a logon) or finishing.
            $limit = $(if ($s.open) { [int]$s.open.limit } else { 600 })
            if ($w.Elapsed.TotalSeconds -gt $limit) {
                Add-Journal 'killed' @{ why = "no end after $limit s, stopped" }
                Stop-Tree $p.Id; [void]$p.WaitForExit(10000)
            }
        }
        if ((Get-RunState $Dir).results.Count -gt $had) { $idle = 0 } else { $idle++ }
        if ($idle -ge 3 -and -not (Get-RunState $Dir).ended) {
            Open-Run $Dir
            Add-Journal 'note' @{ text = 'the engine ended three times without a result' }
            try { Complete-Run } catch { Add-Journal 'end' @{ result = 'FAIL' } }
        }
    }
    Unregister-Engine
}

# ------------------------------------------------------------------ the report

# Goes over the plan, not over the results: what never ran is a FAIL.
function New-Report([string]$Dir) {
    $s = Get-RunState $Dir; $c = $s.start.config
    $steps = @(foreach ($p in @($s.start.plan)) {
        $r = $s.results[$p.name]
        if ($r) { [pscustomobject][ordered]@{ name = $p.name; status = $r.status; seconds = $r.seconds; detail = $r.detail; crashed = [bool]$r.crashed; metrics = $r.metrics; evidence = @($r.evidence); findings = @($r.findings) } }
        else { [pscustomobject][ordered]@{ name = $p.name; status = 'FAIL'; seconds = 0; detail = 'did not run'; crashed = $false; metrics = [pscustomobject]@{}; evidence = @(); findings = @() } }
    })
    [pscustomobject][ordered]@{
        schema = $script:Schema; result = $(if (@($steps | Where-Object status -eq 'FAIL').Count) { 'FAIL' } else { 'PASS' })
        run = (Split-Path $Dir -Leaf); mode = $c.mode; partial = [bool]$c.only; started = $s.start.at; finished = (Now)
        chip = $c.chip; adapter = $c.name; driver = $c.driver; driver_date = $c.driverdate; driver_build = $c.build; wddm = $c.wddm; windows = $c.windows
        settings = @($s.start.settings | Where-Object { $_ } | ForEach-Object { [pscustomobject]@{ key = $(if ($_.path -eq $script:ServiceKey) { 'Parameters' } else { 'Device Parameters' }); name = $_.name; value = $_.value } })
        crashes = $s.crashes; restarts = $s.bootSeen; steps = $steps
    }
}

function Format-Report($r, [switch]$Long) {
    "board-test $($r.run), $($r.mode)$(if ($r.partial) { ' (chosen steps only)' }), $($r.started) to $($r.finished)"
    "$($r.chip), driver $($r.driver) ($($r.driver_date), build $($r.driver_build)), WDDM $($r.wddm), Windows $($r.windows)"
    "settings: $(if (@($r.settings).Count) { (@($r.settings) | ForEach-Object { "$($_.name)=$($_.value)" }) -join ' ' } else { 'none set' })"
    ''
    foreach ($s in @($r.steps)) { '{0,-5} {1,-13} {2}' -f $s.status, $s.name, $s.detail }
    ''
    $n = @{ PASS = 0; FAIL = 0; SKIP = 0 }; foreach ($s in @($r.steps)) { $n[$s.status]++ }
    "$($r.result): $($n.PASS) PASS, $($n.FAIL) FAIL, $($n.SKIP) SKIP$(if ($n.SKIP) { ' (a SKIP is not tested)' })"
    if ($Long) {
        foreach ($s in @($r.steps)) {
            $m = @($s.metrics.PSObject.Properties | ForEach-Object { "$($_.Name)=$($_.Value)" })
            if (-not $m.Count -and -not @($s.evidence).Count -and -not @($s.findings).Count) { continue }
            ''; "== $($s.name), $($s.seconds) s"
            if ($m.Count) { "  $($m -join ' ')" }
            foreach ($l in @($s.evidence)) { "  $l" }
            foreach ($f in @($s.findings)) { "  [$($f.kind)$(if ($f.expected) { ', expected' })] $($f.text)" }
        }
    }
}

# better: which way is up; tol: change below this many percent is noise.
$script:MetricRules = [ordered]@{
    'score' = @{ up = $true; tol = 7 }; 'fps' = @{ up = $true; tol = 15 }; 'p50' = @{ up = $false; tol = 15; abs = 2 }
    'p95' = @{ up = $false; tol = 40; abs = 5 }; 'p99' = @{ up = $false; tol = 50; abs = 10 }
    'decode_ms' = @{ up = $false; tol = 40; abs = 300 }; 'start_ms' = @{ up = $false; tol = 50; abs = 1000 }; 'recover_ms' = @{ up = $false; tol = 50; abs = 1000 }
    'edge_ms' = @{ up = $false; tol = 50; abs = 2000 }
}

# Returns @{lines; worse}.
function Compare-Report($old, $new) {
    $l = @(); $worse = @()
    foreach ($r in $old, $new) { if ($r.schema -ne $script:Schema) { throw "not a result this script can read (schema $($r.schema))" } }
    foreach ($k in 'chip', 'mode', 'driver', 'driver_build', 'wddm', 'windows') { if ("$($old.$k)" -ne "$($new.$k)") { $l += "$k`: $($old.$k) -> $($new.$k)" } }
    $a = @{}; $b = @{}
    foreach ($s in @($old.settings)) { if ($s) { $a["$($s.key)\$($s.name)"] = $s.value } }
    foreach ($s in @($new.settings)) { if ($s) { $b["$($s.key)\$($s.name)"] = $s.value } }
    foreach ($k in (@($a.Keys) + @($b.Keys) | Sort-Object -Unique)) { if ("$($a[$k])" -ne "$($b[$k])") { $l += "setting $(Split-Path $k -Leaf): $(if ($a.ContainsKey($k)) { $a[$k] } else { 'not set' }) -> $(if ($b.ContainsKey($k)) { $b[$k] } else { 'not set' })" } }
    if ("$($old.chip)" -ne "$($new.chip)") { $l += 'different chips: the numbers do not compare' }
    $l += ''
    $names = @(@($old.steps).name) + @(@($new.steps).name) | Select-Object -Unique
    foreach ($n in $names) {
        $o = @($old.steps | Where-Object name -eq $n)[0]; $w = @($new.steps | Where-Object name -eq $n)[0]
        $so = $(if ($o) { $o.status } else { 'absent' }); $sw = $(if ($w) { $w.status } else { 'absent' }); $tag = ''
        if ($sw -eq 'FAIL' -and $so -ne 'FAIL') { $tag = 'WORSE' } elseif ($so -eq 'PASS' -and $sw -ne 'PASS') { $tag = 'NO LONGER TESTED' } elseif ($so -eq 'FAIL' -and $sw -eq 'PASS') { $tag = 'fixed' }
        if ($tag -cmatch '^[A-Z ]+$') { $worse += $n }
        $l += '{0,-13} {1,-6} -> {2,-6} {3}' -f $n, $so, $sw, $tag
        if (-not $o -or -not $w) { continue }
        foreach ($m in @($w.metrics.PSObject.Properties)) {
            $x = $o.metrics.($m.Name); if ($null -eq $x) { continue }
            $x = [double]$x; $y = [double]$m.Value; $t = ''
            $pc = $(if ($x) { 100 * ($y - $x) / $x } else { 0 })
            $rule = $script:MetricRules[$m.Name]
            if ($rule) {
                $by = $(if ($rule.up) { -$pc } else { $pc })
                if ([math]::Abs($pc) -gt $rule.tol -and [math]::Abs($y - $x) -ge [double]$rule.abs) { $t = $(if ($by -gt 0) { 'WORSE' } else { 'better' }) }
                if ($t -eq 'WORSE') { $worse += "$n $($m.Name)" }
            }
            $l += '    {0,-11} {1,9} -> {2,9}  {3,6:+0;-0;0} %  {4}' -f $m.Name, $x, $y, $pc, $t
        }
    }
    $l += ''
    $l += $(if ($worse.Count) { "WORSE: $($worse -join ', ')" } else { 'no regression' })
    @{ lines = $l; worse = $worse }
}

# ------------------------------------------------------------------ in the desktop session

$script:Native = @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Runtime.InteropServices; using System.Threading;
public static class BtDesk {
  [DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint f);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int x, int y, uint d, UIntPtr e);
  [DllImport("winmm.dll")] public static extern uint timeBeginPeriod(uint p);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int hh, uint f);
  [DllImport("user32.dll", SetLastError = true)] static extern IntPtr OpenInputDesktop(uint f, bool inherit, uint access);
  [DllImport("user32.dll")] static extern bool CloseDesktop(IntPtr h);
  [DllImport("dwmapi.dll")] static extern int DwmFlush();
  [DllImport("dwmapi.dll")] static extern int DwmIsCompositionEnabled(out bool on);
  public static bool Locked() { IntPtr h = OpenInputDesktop(0, false, 1); if (h == IntPtr.Zero) return true; CloseDesktop(h); return false; }
  public static bool Composed() { bool on; return DwmIsCompositionEnabled(out on) == 0 && on; }
  // How often the desktop composes, measured on a thread of its own.
  public static volatile bool Done; public static int Frames, Errors, Over40, Over60, Over100; public static double Fps, P50, P95, P99, Max;
  public static void Pace(int warmMs, int ms) {
    Done = false; Thread t = new Thread(delegate() {
      List<double> l = new List<double>(); Stopwatch s = Stopwatch.StartNew(); Errors = 0;
      while (s.ElapsedMilliseconds < warmMs) if (DwmFlush() < 0) Thread.Sleep(5);
      double p = s.Elapsed.TotalMilliseconds, st = p, sum = 0;
      while (p - st < ms) { if (DwmFlush() < 0) { Errors++; Thread.Sleep(5); } double n = s.Elapsed.TotalMilliseconds; l.Add(n - p); sum += n - p; p = n; }
      l.Sort(); int c = l.Count; Frames = c; Over40 = Over60 = Over100 = 0;
      foreach (double x in l) { if (x > 40) Over40++; if (x > 60) Over60++; if (x > 100) Over100++; }
      Fps = 1000.0 * c / sum; P50 = l[c / 2]; P95 = l[(int)(c * 0.95)]; P99 = l[(int)(c * 0.99)]; Max = l[c - 1]; Done = true; });
    t.IsBackground = true; t.Priority = ThreadPriority.Highest; t.Start(); }

  [StructLayout(LayoutKind.Sequential)] public struct LUID { public uint Lo; public int Hi; }
  [StructLayout(LayoutKind.Sequential)] public struct PATH { public LUID sa; public uint sid, smode, sflags; public LUID ta; public uint tid, tmode, tech, rot, scl, rn, rd, so; public int avail; public uint tst, flags; }
  [StructLayout(LayoutKind.Sequential)] public struct MODE { public uint type, id; public LUID a; [MarshalAs(UnmanagedType.ByValArray, SizeConst = 48)] public byte[] u; }
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct ANAME { public uint type, size; public LUID a; public uint id; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string path; }
  [DllImport("user32.dll")] static extern int GetDisplayConfigBufferSizes(uint f, out uint np, out uint nm);
  [DllImport("user32.dll")] static extern int QueryDisplayConfig(uint f, ref uint np, [Out] PATH[] p, ref uint nm, [Out] MODE[] m, IntPtr t);
  [DllImport("user32.dll", EntryPoint = "QueryDisplayConfig")] static extern int QueryCurrent(uint f, ref uint np, [Out] PATH[] p, ref uint nm, [Out] MODE[] m, out uint topo);
  [DllImport("user32.dll")] static extern int DisplayConfigGetDeviceInfo(ref ANAME n);
  [DllImport("user32.dll")] public static extern int SetDisplayConfig(uint np, IntPtr p, uint nm, IntPtr m, uint f);
  static PATH[] Query(uint f, out MODE[] m) { uint np, nm; int r = 122; PATH[] p = null; m = null;
    for (int i = 0; i < 5 && r == 122; i++) { GetDisplayConfigBufferSizes(f, out np, out nm); p = new PATH[np]; m = new MODE[nm]; r = QueryDisplayConfig(f, ref np, p, ref nm, m, IntPtr.Zero); Array.Resize(ref p, (int)np); }
    if (r != 0) throw new Exception("QueryDisplayConfig answered " + r); return p; }
  // width|height|hz|tech|adapter path, one for each active screen
  public static string[] Active() { MODE[] m; List<string> l = new List<string>();
    foreach (PATH p in Query(2, out m)) { if ((p.flags & 1) == 0) continue;
      ANAME n = new ANAME(); n.type = 4; n.size = (uint)Marshal.SizeOf(typeof(ANAME)); n.a = p.ta; DisplayConfigGetDeviceInfo(ref n);
      uint w = 0, h = 0; if (p.smode < m.Length) { w = BitConverter.ToUInt32(m[p.smode].u, 0); h = BitConverter.ToUInt32(m[p.smode].u, 4); }
      l.Add(w + "|" + h + "|" + (p.rd == 0 ? 0 : Math.Round((double)p.rn / p.rd, 2)).ToString(System.Globalization.CultureInfo.InvariantCulture) + "|" + p.tech + "|" + n.path); }
    return l.ToArray(); }
  public static int Connected() { MODE[] m; List<string> l = new List<string>(); foreach (PATH p in Query(1, out m)) { string k = p.ta.Lo + "/" + p.tid; if (p.avail != 0 && !l.Contains(k)) l.Add(k); } return l.Count; }
  public static uint Topology() { uint np, nm, t = 0; if (GetDisplayConfigBufferSizes(4, out np, out nm) != 0) return 0; PATH[] p = new PATH[np]; MODE[] m = new MODE[nm]; return QueryCurrent(4, ref np, p, ref nm, m, out t) == 0 ? t : 0; }
}
'@

$script:Page = @'
<!DOCTYPE html><meta charset=utf-8><title>wait</title><body style="margin:0;background:#fff;font:20px Segoe UI">
<div>The quick brown fox 0123456789</div><canvas id=c width=700 height=700></canvas><script>
window.onerror=function(m){document.title='ERR '+m};
var c=document.getElementById('c'),g=c.getContext('webgl2',{preserveDrawingBuffer:true});if(!g)throw 'no WebGL 2';
c.addEventListener('webglcontextlost',function(){document.title='ERR context lost';g=null});
function P(fs){var p=g.createProgram();[[g.VERTEX_SHADER,'#version 300 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}'],[g.FRAGMENT_SHADER,'#version 300 es\nprecision highp float;uniform float t;out vec4 o;'+fs]].forEach(function(x){var h=g.createShader(x[0]);g.shaderSource(h,x[1]);g.compileShader(h);if(!g.getShaderParameter(h,g.COMPILE_STATUS))throw g.getShaderInfoLog(h);g.attachShader(p,h)});g.linkProgram(p);return p}
var a=P('void main(){o=vec4(fract(gl_FragCoord.xy),floor(gl_FragCoord.x)/255.,1);}');g.viewport(0,0,256,256);g.useProgram(a);g.drawArrays(g.TRIANGLES,0,3);
var b=new Uint8Array(262144),bad=0,i;g.readPixels(0,0,256,256,g.RGBA,g.UNSIGNED_BYTE,b);for(i=0;i<65536;i++)if(Math.abs(b[4*i]-127.5)>1||Math.abs(b[4*i+1]-127.5)>1||Math.abs(b[4*i+2]-(i&255))>1)bad++;
var e=g.getExtension('WEBGL_debug_renderer_info'),r=g.getParameter(e?e.UNMASKED_RENDERER_WEBGL:g.RENDERER);
var q=P('void main(){vec2 u=(gl_FragCoord.xy-350.)/350.;float v=0.;for(int i=0;i<20;i++){float f=float(i);v+=.02/abs(length(u-.5*vec2(sin(t+f),cos(t*.7+f*1.3)))-.2);}float k=mod(floor(gl_FragCoord.x/50.)+floor(gl_FragCoord.y/50.),2.);o=vec4(v*vec3(.2,.5,1)+.15*k,1);}');g.viewport(0,0,700,700);
var k=0,n=0,s=performance.now();(function f(x){if(!g)return;g.useProgram(q);g.uniform1f(g.getUniformLocation(q,'t'),x/1000);g.drawArrays(g.TRIANGLES,0,3);n++;var d=x-s;if(d>2000){document.title='OK n='+(++k)+' bad='+bad+' fps='+(n*1000/d).toFixed(1)+' err='+g.getError()+' renderer='+r;n=0;s=x}requestAnimationFrame(f)})(s);
</script>
'@

function Desk-awake($p) {
    [void][BtDesk]::SetThreadExecutionState([uint32]2147483651)      # continuous, system, display
    $w = [Diagnostics.Stopwatch]::StartNew()
    # The run removes its desk directory when it ends.
    while ($w.Elapsed.TotalHours -lt 4 -and (Test-Path -LiteralPath (Join-Path $Run 'desk'))) {
        [BtDesk]::mouse_event(1, 2, 0, 0, [UIntPtr]::Zero); [BtDesk]::mouse_event(1, -2, 0, 0, [UIntPtr]::Zero)
        Start-Sleep 15
    }
}

function Desk-screens($p) {
    $l = @([BtDesk]::Active() | ForEach-Object {
        $f = $_ -split '\|', 5
        [pscustomobject]@{ width = [int]$f[0]; height = [int]$f[1]; hz = [double]::Parse($f[2], [Globalization.CultureInfo]::InvariantCulture)
            virtual = $f[3] -in '15', '17'; adapter = "$($f[4])"; mali = $f[4] -match 'ACPI#RKCP(7402|6402|7410)#' }
    })
    @{ screens = $l; connected = [BtDesk]::Connected(); topology = [int][BtDesk]::Topology(); locked = [BtDesk]::Locked(); composed = [BtDesk]::Composed() }
}

function Desk-settopology($p) {
    $r = [BtDesk]::SetDisplayConfig(0, [IntPtr]::Zero, 0, [IntPtr]::Zero, [uint32](0x80 -bor [int]$p.id))
    Start-Sleep 5
    @{ code = $r; active = @([BtDesk]::Active()).Count }
}

# DwmFlush while a small window moves.
function Measure-Pace([int]$Warm, [int]$Sec) {
    Add-Type -AssemblyName System.Windows.Forms, System.Drawing
    [void][BtDesk]::timeBeginPeriod(1)
    $hz = 60.0; $a = @([BtDesk]::Active() | ForEach-Object { [double]::Parse(($_ -split '\|')[2], [Globalization.CultureInfo]::InvariantCulture) } | Where-Object { $_ -gt 1 })
    if ($a.Count) { $hz = ($a | Measure-Object -Minimum).Minimum }
    $b = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea
    $f = New-Object Windows.Forms.Form -Property @{ Text = 'board-test'; StartPosition = 'Manual'; ShowInTaskbar = $false; TopMost = $true; BackColor = 'SteelBlue' }
    $f.Size = New-Object Drawing.Size ([int]($b.Width / 5)), ([int]($b.Height / 5))
    $f.Location = New-Object Drawing.Point ([int]($b.X + $b.Width * 0.4)), ([int]($b.Y + $b.Height * 0.7))
    $f.Show()
    try {
        [BtDesk]::Pace($Warm * 1000, $Sec * 1000)
        $s = [Diagnostics.Stopwatch]::StartNew()
        while (-not [BtDesk]::Done) {
            if ($s.Elapsed.TotalSeconds -gt $Warm + $Sec + 30) { throw 'the desktop stopped composing (DwmFlush does not return)' }
            $x = [int]($b.X + $b.Width * (0.4 + 0.3 * [Math]::Sin($s.Elapsed.TotalSeconds * 2)))
            [void][BtDesk]::SetWindowPos($f.Handle, [IntPtr]::Zero, $x, $f.Top, 0, 0, 0x15)
            [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 4
        }
    } finally { $f.Close() }
    [ordered]@{ hz = $hz; frames = [BtDesk]::Frames; errors = [BtDesk]::Errors; fps = [math]::Round([BtDesk]::Fps, 1); p50 = [math]::Round([BtDesk]::P50, 1); p95 = [math]::Round([BtDesk]::P95, 1)
        p99 = [math]::Round([BtDesk]::P99, 1); max = [math]::Round([BtDesk]::Max, 1); over40 = [BtDesk]::Over40; over60 = [BtDesk]::Over60; over100 = [BtDesk]::Over100 }
}
function Desk-pace($p) { Measure-Pace 2 ([int]$p.seconds) }

function Start-GpuTest([string]$Exe, [int]$Sec) {
    $a = "/test=fur /width=1024 /height=640 /benchmark /benchmark_duration_ms=$($Sec * 1000) /no_scorebox"
    Start-Process $Exe -WorkingDirectory (Split-Path $Exe) -ArgumentList $a -PassThru
}
function Desk-load($p) {
    $g = Start-GpuTest $p.exe ([int]$p.seconds)
    Start-Sleep 6
    if ($g.HasExited) { throw "GpuTest ended at once ($($g.ExitCode))" }
    @{ pid = $g.Id }
}
function Desk-furmark($p) {
    $csv = Join-Path (Split-Path $p.exe) '_geeks3d_gputest_scores.csv'
    # The file keeps old scores: only a line added by this run counts.
    $n = @(Get-Content -LiteralPath $csv -ErrorAction SilentlyContinue).Count
    $g = Start-GpuTest $p.exe ([int]$p.seconds)
    try {
        $r = Measure-Pace 8 ([int]$p.seconds - 14)
        if ($g.HasExited) { throw 'GpuTest ended while the desktop was being measured' }
        if (-not $g.WaitForExit(40000)) { throw 'GpuTest did not end' }
    } finally { if (-not $g.HasExited) { $g | Stop-Process -Force } }
    Start-Sleep 2
    $l = @(Get-Content -LiteralPath $csv -ErrorAction SilentlyContinue)
    $r['score'] = 0; $r['row'] = ''
    if ($l.Count -gt $n) { $r['row'] = "$($l[-1])"; $v = 0.0; if ([double]::TryParse(($l[-1] -split ',')[-1].Trim(' "'), [ref]$v)) { $r['score'] = $v } }
    $r
}

function Desk-exec($p) {
    $w = [Diagnostics.Stopwatch]::StartNew()
    $r = Invoke-Exe $p.exe $p.arg ([int]$p.seconds)
    # The end is what matters, and the start may be long.
    $e = "$($r.err)"; if ($e.Length -gt 200000) { $e = $e.Substring($e.Length - 200000) }
    @{ code = $r.code; timedout = $r.timedout; out = $r.out; err = $e; ms = [int]$w.Elapsed.TotalMilliseconds }
}

function Desk-webgl($p) {
    $prof = Join-Path $Run "desk\edge-board-test-$Id"
    $html = Join-Path $Run "desk\gl-$Id.html"
    [IO.File]::WriteAllText($html, $script:Page)
    $a = "--remote-debugging-port=0 `"--user-data-dir=$prof`" --no-first-run --no-default-browser-check --new-window $($p.flags) `"$(([Uri]$html).AbsoluteUri)`""
    $w = [Diagnostics.Stopwatch]::StartNew()
    $g = Start-Process $p.exe -ArgumentList $a -PassThru
    try {
        $port = Join-Path $prof 'DevToolsActivePort'
        if (-not (Wait-For { Test-Path -LiteralPath $port } 40)) { throw 'Edge did not start' }
        $script:Url = "http://127.0.0.1:$(@(Get-Content -LiteralPath $port)[0])/json"; $script:Title = ''
        $read = { try { $script:Title = "$(@(Invoke-RestMethod $script:Url -TimeoutSec 5 | ForEach-Object { $_ } | Where-Object { $_.url -like '*gl-*.html' })[0].title)" } catch { }; $script:Title -match '^(OK|ERR) ' }
        if (-not (Wait-For $read 60 1)) { throw "the WebGL page did not draw (title '$($script:Title)')" }
        $ms = [int]$w.Elapsed.TotalMilliseconds
        Start-Sleep ([int]$p.hold)
        # The page counts in its title: one that stands still is a failure.
        $script:First = $script:Title; $script:Title = ''
        if ($script:First -like 'OK*' -and -not (Wait-For { (& $read) -and $script:Title -ne $script:First } 15 1)) { throw "the WebGL page stopped drawing ($($script:First))" }
        if (-not $script:Title) { $script:Title = $script:First }
        @{ title = $script:Title; ms = $ms }
    } finally {
        Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.CommandLine -like "*edge-board-test-$Id*" } |
            ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    }
}

function Invoke-Helper([string]$Kind) {
    $d = Join-Path $Run 'desk'
    try {
        Add-Type -TypeDefinition $script:Native
        $p = $(if (Test-Path -LiteralPath "$d\$Id.in.json") { ConvertFrom-Json ([IO.File]::ReadAllText("$d\$Id.in.json")) })
        $r = & "Desk-$Kind" $p
    } catch { $r = @{ error = "$($_.Exception.Message)" } }
    if ($Kind -ne 'awake') { Write-Text "$d\$Id.out.json" (ConvertTo-Json ([pscustomobject]$r) -Depth 6) }
}

# ------------------------------------------------------------------ the command

function Find-Tool([string]$Given, [string]$Name) {
    if ($Given) { if (-not (Test-Path -LiteralPath $Given)) { throw "no $Given" }; return (Resolve-Path -LiteralPath $Given).ProviderPath }
    $c = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($c) { return $c.Source }
    $dirs = @((Split-Path $script:Self), 'C:\mali', 'C:\qa', 'C:\nexttest', 'C:\r88v', 'C:\tools', "$env:USERPROFILE\Desktop", "$env:USERPROFILE\Downloads") | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
    foreach ($d in $dirs) {
        $f = Get-ChildItem -LiteralPath $d -Filter $Name -File -Recurse -Depth 2 -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($f) { return $f.FullName }
    }
    ''
}
function Find-Clips([string]$Given) {
    if ($Given) { if (-not (Test-Path -LiteralPath $Given)) { throw "no $Given" }; return (Resolve-Path -LiteralPath $Given).ProviderPath }
    foreach ($d in (Join-Path (Split-Path $script:Self) 'clips'), 'C:\mali\clips') { if (Test-Path -LiteralPath $d) { return $d } }
    ''
}
# The CI artifact d3d11-tests: arm64, x64 and x86, each with cstest.exe and
# d3d11gaps.exe (the driver goes by those names).
function Find-D3d11 { foreach ($d in (Join-Path (Split-Path $script:Self) 'd3d11'), 'C:\mali\d3d11') { if (Test-Path -LiteralPath $d) { return $d } }; '' }
function Find-Edge { foreach ($b in ${env:ProgramFiles(x86)}, $env:ProgramFiles) { if ($b -and (Test-Path "$b\Microsoft\Edge\Application\msedge.exe")) { return "$b\Microsoft\Edge\Application\msedge.exe" } }; '' }
function Test-Admin { ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) }

# SYSTEM runs the copy in here: only administrators may change it. The desk
# directory is where the logged-in user's part writes.
function New-RunDirectory([string]$Dir) {
    [void](New-Item -ItemType Directory -Force $Dir)
    & icacls.exe $Dir /inheritance:r /grant '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-32-545:(OI)(CI)RX' | Out-Null
    if ($LASTEXITCODE) { throw "cannot set the rights of $Dir" }
    [void](New-Item -ItemType Directory -Force "$Dir\desk")
    & icacls.exe "$Dir\desk" /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null
    Copy-Item -LiteralPath $script:Self "$Dir\board-test.ps1"
    if (Test-Path -LiteralPath $script:More) { Copy-Item -LiteralPath $script:More "$Dir\board-test-more.ps1" }
}

function Get-Runs([string]$Root) { @(Get-ChildItem -LiteralPath $Root -Directory -ErrorAction SilentlyContinue | Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'journal.jsonl') } | Sort-Object Name) }

# Ends every run that has not ended, and puts back what it changed.
function Stop-Runs([string]$Root) {
    Stop-EngineTask; Unregister-Engine; Stop-Desk
    foreach ($r in Get-Runs $Root) {
        if ((Get-RunState $r.FullName).ended -or -not (Get-RunState $r.FullName).start) { continue }
        Open-Run $r.FullName
        $left = Restore-All -Held
        if ((Get-RunState $r.FullName).live) { "$($r.Name): the driver goes on with the test's settings until it starts again: restart Windows" }
        Remove-LogMarkers
        Remove-Item -LiteralPath (Join-Path $r.FullName 'desk') -Recurse -Force -ErrorAction SilentlyContinue
        Add-Journal 'end' @{ result = 'FAIL'; stopped = $true }
        if ($left.Count) { "$($r.Name): not put back: $($left -join '; ')" } else { "$($r.Name): stopped, everything put back" }
    }
}

function New-Run {
    $d = Get-MaliDevice
    if (-not $d) { throw 'no Mali display adapter (ACPI\RKCP7402, RKCP6402 or RKCP7410)' }
    $script:Dev = $d.id
    if ($Mode -notin 'quick', 'full' -and -not (Test-Path -LiteralPath $script:More)) { throw "-Mode $Mode needs board-test-more.ps1 next to board-test.ps1" }
    $user = Get-DesktopUser
    if (-not $user -and -not $NoDesktop) { throw 'nobody is logged on at the screen: log on, or give -NoDesktop to skip what needs it' }
    $names = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
    $plan = @(Get-Plan $Mode $names)
    $t = Read-Trace $d.id; $i = Get-DriverInfo $d.id
    $cfg = [ordered]@{ mode = $Mode; only = ($names.Count -gt 0); device = $d.id; chip = $d.chip; name = $d.name; driver = $i.version; driverdate = $i.date; build = $t['Build']
        wddm = (Format-Wddm $t['WddmVersion']); windows = (Get-WindowsInfo); desktop = (-not $NoDesktop); black = [bool]$AllowBlackScreen
        gputest = (Find-Tool $GpuTest 'GpuTest.exe'); ffmpeg = (Find-Tool $Ffmpeg 'ffmpeg.exe'); m5test = (Find-Tool $M5Test 'm5test.exe'); clips = (Find-Clips $Clips); edge = (Find-Edge); edgeflags = $EdgeFlags
        rounds = $Rounds; siegetest = (Find-Tool '' 'siegetest.exe'); isotest = (Find-Tool '' 'isotest.exe'); d3d11 = (Find-D3d11) }
    $dir = Join-Path $Out (Get-Date -Format 'yyyyMMdd-HHmmss')
    New-RunDirectory $dir
    $script:RunDir = $dir
    $heads = [pscustomobject]@{ System = (Get-LogHead 'System'); Application = (Get-LogHead 'Application') }
    foreach ($l in 'System', 'Application') { Write-LogMarker $l "board-test $(Split-Path $dir -Leaf) starts" }
    Add-Journal 'start' @{ config = [pscustomobject]$cfg; plan = $plan; settings = @(Read-Settings $d.id); heads = $heads; cursor = (New-Cursor); boot = (Get-BootId) }
    $dir
}

function Watch-Run([string]$Dir) {
    $seen = 0; $s = Get-RunState $Dir; $gone = 0
    $limit = 1200 + (@($s.start.plan) | Measure-Object limit -Sum).Sum
    $w = [Diagnostics.Stopwatch]::StartNew(); $size = -1
    while ($true) {
        if ($size -ne (Get-JournalSize $Dir)) { $size = Get-JournalSize $Dir; $s = Get-RunState $Dir }
        $r = @($s.results.Values)
        for (; $seen -lt $r.Count; $seen++) { Write-Host ('{0} {1,-5} {2,-13} {3}' -f "$($r[$seen].at)".Substring(11), $r[$seen].status, $r[$seen].name, $r[$seen].detail) }
        if ($s.ended) { return $true }
        if (Test-EngineRunning) { $gone = 0 } else { $gone++ }
        if ($gone -gt 6 -or $w.Elapsed.TotalSeconds -gt $limit) { return $false }
        Pause-Sec 5
    }
}

function Show-Status([string]$Dir) {
    $s = Get-RunState $Dir
    $f = Join-Path $Dir 'result.json'
    if (Test-Path -LiteralPath $f) {
        $r = ConvertFrom-Json ([IO.File]::ReadAllText($f))
        Format-Report $r | Out-Host; Write-Host "`n$(Join-Path $Dir 'result.txt'), result.json"
        return $(if ($r.result -eq 'PASS') { 0 } else { 1 })
    }
    foreach ($r in $s.results.Values) { Write-Host ('{0,-5} {1,-13} {2}' -f $r.status, $r.name, $r.detail) }
    if ($s.ended) { Write-Host 'stopped before its end'; return 1 }
    if (Test-EngineRunning) { Write-Host "still running: $(if ($s.open) { $s.open.name } else { 'between two steps' })"; return 3 }
    Write-Host "not running$(if ($s.open) { ", last step $($s.open.name)" }): it goes on when Windows starts again; -Stop ends it"
    3
}

function Invoke-Main {
    if ($Compare.Count) {
        $f = @($Compare | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
        if ($f.Count -lt 2) {
            $n = Get-Runs $Out | Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'result.json') } | Select-Object -Last 1
            if (-not $n) { throw "no result in $Out" }
            $f += Join-Path $n.FullName 'result.json'
        }
        $r = @($f[0..1] | ForEach-Object { ConvertFrom-Json ([IO.File]::ReadAllText((Resolve-Path -LiteralPath $_).ProviderPath)) })
        $c = Compare-Report $r[0] $r[1]
        $c.lines | Out-Host
        return $(if ($c.worse.Count) { 1 } else { 0 })
    }
    $last = Get-Runs $Out | Select-Object -Last 1
    if ($Status) { if (-not $last) { throw "no run in $Out" }; return Show-Status $last.FullName }
    if (-not (Test-Admin)) { throw 'run it as an administrator (an SSH session of one is)' }
    if ($Stop) { Stop-Runs $Out | Out-Host; return 0 }
    if (Test-EngineRunning) { throw 'a test is running: -Status shows it, -Stop ends it' }
    Stop-Runs $Out | Out-Host
    $dir = New-Run
    Register-Engine $dir
    Write-Host "$dir, about $(@{ quick = 5; full = 20; isolation = 11 + 2 * $Rounds; tenbit = 5; d3d11 = 35 }[$Mode]) minutes. It goes on without this window."
    if ($NoWait) { return 0 }
    if (-not (Wait-For { Test-EngineRunning } 20)) { Write-Host 'the task did not start'; return 2 }
    [void](Watch-Run $dir)
    Write-Host ''
    Show-Status $dir
}

if (Test-Path -LiteralPath $script:More) { . $script:More }
# Dot-sourced (tests/board-test): only the functions.
if ($MyInvocation.InvocationName -eq '.') { return }
if ($Helper) { Invoke-Helper $Helper; exit 0 }
if ($Supervise) { Invoke-Supervisor $Run; exit 0 }
if ($Engine) { Invoke-Engine $Run; exit 0 }
try { $code = Invoke-Main } catch { Write-Host "board-test: $($_.Exception.Message)"; exit 2 }
exit ([int]@($code)[-1])

# SPDX-License-Identifier: GPL-2.0
# Every screen of the board at once: what Windows shows, what the driver did,
# and the frame rate of each screen (docs/DUAL-DISPLAY.md, "Checking several
# screens").
#
#   powershell -ExecutionPolicy Bypass -File four-displays.ps1 -Extend -Row
#
# Works from SSH, as an administrator: the pictures run as a task in the
# session of the user logged on at the board. Needs fourscreens.exe (artifact
# m3test-arm64) next to this script. Writes text files into -Out, and changes
# no setting. Exit code: 0 all well, 1 a check failed, 2 it could not run.
param(
    [int]$Seconds = 75,         # pictures; 75 gives two of the driver's 30 s snapshots
    [int]$Expect = 0,           # so many screens must be lit; 0: as many as are connected
    [switch]$Extend,            # light every connected monitor as one desktop
    [switch]$Row,               # screens in a row, the primary at the left
    [switch]$Each,              # first each screen alone, 10 s, to compare with
    [switch]$ListOnly,          # no pictures
    [string]$Exe = "$PSScriptRoot\fourscreens.exe",
    [string]$Out = "C:\mali\four-$(Get-Date -f yyyyMMdd-HHmmss)"
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$failed = 0
$began = Get-Date

if (-not (Test-Path $Exe)) { Write-Host "no $Exe (artifact m3test-arm64)"; exit 2 }
$Exe = (Resolve-Path $Exe).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$report = "$Out\report.txt"
function Say($Text) { $Text | ForEach-Object { "$_" } | Tee-Object -FilePath $report -Append | Out-Host }
function Verdict([bool]$Ok, [string]$What) {
    Say "$(if ($Ok) { 'PASS' } else { 'FAIL' })  $What"
    if (-not $Ok) { $script:failed++ }
}

# ---- fourscreens in the desktop's session
$session0 = (Get-Process -Id $PID).SessionId -eq 0
$user = $null
if ($session0) {
    foreach ($p in Get-CimInstance Win32_Process -Filter "Name='explorer.exe'") {
        $o = Invoke-CimMethod -InputObject $p -MethodName GetOwner
        if ($o.User) { $user = "$($o.Domain)\$($o.User)"; break }
    }
    if (-not $user) { Say 'nobody is logged on at the board'; exit 2 }
}
$no = 0
$lastCode = 0
# Runs it, calls $While about once a second, and gives back what it printed.
function Four([string]$Arguments, [int]$Sec = 40, [scriptblock]$While = {}) {
    $script:no++
    $txt = "$Out\fourscreens-$($script:no).txt"
    # The exit code goes last into the file; the file is there from the start.
    $cmd = "/d /c `"`"$Exe`" $Arguments > `"$txt`" 2>&1 & call echo exit code %^errorlevel% >> `"$txt`"`""
    $task = "four-displays-$PID-$($script:no)"
    $proc = $null
    if ($session0) {
        $a = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\conhost.exe" -Argument "--headless $env:SystemRoot\System32\cmd.exe $cmd"
        $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::FromSeconds($Sec + 30))
        # The user must be able to write into the folder.
        & icacls $Out /grant "${user}:(OI)(CI)M" | Out-Null
        [void](Register-ScheduledTask -TaskName $task -Action $a -Settings $s -Force -Principal (New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited))
        Start-ScheduledTask -TaskName $task
    } else {
        $proc = Start-Process cmd.exe -ArgumentList $cmd -WindowStyle Hidden -PassThru
    }
    try {
        $w = [Diagnostics.Stopwatch]::StartNew()
        do {
            Start-Sleep -Milliseconds 900
            & $While
            $t = if (Test-Path $txt) { @(Get-Content $txt) } else { @() }
            $end = @($t | Where-Object { $_ -match '^exit code (-?\d+)' }).Count
        } while (-not $end -and $w.Elapsed.TotalSeconds -lt $Sec)
    } finally {
        if ($session0) {
            Stop-ScheduledTask -TaskName $task -ErrorAction SilentlyContinue
            Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue
        }
        Get-Process fourscreens -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    }
    if (-not $end) {
        $script:lastCode = -1
        return @($t) + "no answer from fourscreens in $Sec s"
    }
    [void]("$($t[-1])" -match '(-?\d+)')
    $script:lastCode = [int]$Matches[1]
    return @($t | Where-Object { $_ -notmatch '^exit code ' })
}

# ---- the driver's settings and trace values
$dev = Get-PnpDevice -Class Display -PresentOnly -ErrorAction SilentlyContinue | Where-Object InstanceId -like 'ACPI\RKCP*' | Select-Object -First 1
$key = if ($dev) { "HKLM:\SYSTEM\CurrentControlSet\Enum\$($dev.InstanceId)\Device Parameters" }
function Trace {
    $h = [ordered]@{}
    if ($key -and (Test-Path "$key\maliwddm")) {
        $k = Get-Item "$key\maliwddm"
        foreach ($n in $k.GetValueNames() | Sort-Object) {
            $v = $k.GetValue($n)
            if ($v -is [int]) { $h[$n] = [BitConverter]::ToUInt32([BitConverter]::GetBytes($v), 0) }
        }
    }
    $h
}
function Hex($H, [string]$Name) { if ($H.Contains($Name)) { '{0}=0x{1:x}' -f $Name, $H[$Name] } }

Say "four-displays.ps1 $(Get-Date -f 'yyyy-MM-dd HH:mm:ss')"
$os = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
Say "Windows $($os.CurrentBuild).$($os.UBR), firmware $((Get-CimInstance Win32_BIOS).SMBIOSBIOSVersion)"
if ($dev) {
    $ver = (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName DEVPKEY_Device_DriverVersion).Data
    Say "display adapter $($dev.InstanceId), driver $ver, $($dev.Status)"
    $set = Get-ItemProperty $key
    Say ('settings: ' + (('HdmiHpd', 'HdmiExtend', 'HdmiExclusive', 'HdmiDuplicate', 'UsbcDp', 'Displays4', 'Rk3588HdmiPort', 'AfbcScanOut', 'HdmiDiag' |
        ForEach-Object { "$_=$(if ($null -ne $set.$_) { $set.$_ } else { 'default' })" }) -join ' '))
} else { Say 'no Mali display adapter: Windows only' }

# ---- the desktop
Say "`n== screens"
Say (Four 'list')
if ($Extend) { Say "`n== extend"; Say (Four 'extend' 60); Verdict ($lastCode -eq 0) 'every connected monitor is lit, none duplicated' }
if ($Row) { Say "`n== in a row"; Say (Four 'row' 60); Verdict ($lastCode -eq 0) 'the screens are in a row' }
$list = @(Four 'list')
$counts = $list | Where-Object { $_ -match '^(\d+) lit, (\d+) connected' } | Select-Object -Last 1
$lit = 0; $connected = 0
if ($counts -match '^(\d+) lit, (\d+) connected') { $lit = [int]$Matches[1]; $connected = [int]$Matches[2] }
$want = if ($Expect) { $Expect } else { $connected }
Verdict ($lit -gt 0 -and $lit -ge $want) "$lit screens lit, $want wanted"

# ---- the pictures
if (-not $ListOnly) {
    if ($Each) {
        foreach ($n in 1..$lit) { Say "`n== screen $n alone"; Say (Four "run 10 $n" 60) }
    }
    # The driver writes Per_* every 5 to 30 s, Per_N last, Per_Ms its own time.
    $first = $null; $last = $null
    Say "`n== all at once"
    $txt = Four "run $Seconds" ($Seconds + 45) {
        $t = Trace
        if (-not $t.Contains('Per_N')) { return }
        if (-not $script:first) { $script:first = $t; $script:last = $t }
        elseif ($t['Per_N'] -ne $script:last['Per_N']) {
            # The snapshot in the key at the start is from before the pictures.
            if ($script:skipped) { $script:last = $t } else { $script:first = $t; $script:last = $t; $script:skipped = $true }
        }
    }
    Say $txt
    Verdict ($lastCode -eq 0) 'every screen keeps 95 % of its refresh rate'
    if ($first -and $last['Per_N'] -ne $first['Per_N'] -and $last['Per_Ms'] -gt $first['Per_Ms']) {
        $s = ($last['Per_Ms'] - $first['Per_Ms']) / 1000
        Say ("`n== the driver's counters, {0:n1} s of it (a source is one screen, in the driver's order)" -f $s)
        foreach ($p in $last.Keys | Where-Object { $_ -match '^Per\d?_Flips$' } | ForEach-Object { $_ -replace 'Flips$' }) {
            $row = foreach ($c in 'Flips', 'Scanned', 'Copied', 'Vsyncs', 'NotMapped', 'Invisible', 'CopySkips') {
                if ($last.Contains("$p$c") -and $first.Contains("$p$c")) { '{0} {1:n1}/s' -f $c, (([double]$last["$p$c"] - $first["$p$c"]) / $s) }
            }
            $tgt = if ($p -eq 'Per_') { 'Per_VsyncTgt' } else { "${p}Target" }
            Say ('{0,-6} target {1}: {2}' -f $p.TrimEnd('_'), $last[$tgt], ($row -join ', '))
        }
        $f = $last['Per_Faults']
        if ($null -ne $f) { Verdict ($f -eq $first['Per_Faults']) "no new scan-out fault (Per_Faults $f)" }
    } elseif ($dev) { Say 'the driver wrote fewer than two snapshots: no rates from it (use -Seconds 75 or more)' }
}

# ---- what the driver says
$t = Trace
if ($t.Count) {
    Say "`n== the driver"
    foreach ($g in @('Hpd_Children', 'Hpd_State', 'Hpd_ExtendSetting', 'Dual_On', 'Dual_IsSup', 'Dual_Commits', 'Dual_Commit', 'Dual_Commit3', 'Dual_CommitStatus', 'Dual_Fails'),
        @('Mset_Step', 'Mset_Status', 'R88_MsetPort', 'R88_HdmiVp', 'R88_DualOff', 'R88_PortSel', 'R88_LayerSel', 'R88_Mix', 'R88_IfEn', 'R88_IfCtrl'),
        @('Dp_Setting', 'Dp_On', 'Dp_Connected', 'Dp_Off', 'Dp_Child', 'Dp_Sources3', 'Dp_Lanes', 'Dp_TrainStep', 'Dp_TrainRate', 'Dp_Dclk', 'Dp_Step', 'Dp_Status', 'Dp_GenInt')) {
        $l = @($g | ForEach-Object { Hex $t $_ })
        if ($l) { Say ($l -join ' ') }
    }
    $why = @{ 1 = 'the display power domain is off'; 2 = 'a mapping failed'; 3 = 'the firmware did not enter DisplayPort mode'; 4 = 'a one-lane monitor'
        5 = 'the USB-C PHY is in reset'; 6 = 'no free layer' }
    if ($t['Dp_Off']) { Say "DisplayPort is off: $($why[[int]$t['Dp_Off']])" }
    if ($t.Contains('Dp_GenInt')) { Verdict (-not ($t['Dp_GenInt'] -band 0x40)) 'no DisplayPort FIFO overflow' }
    $t.Keys | ForEach-Object { '{0,-24} 0x{1:x8} {1}' -f $_, $t[$_] } | Set-Content "$Out\trace.txt"
    Say "all $($t.Count) values: $Out\trace.txt"
}
$ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $began; Level = 1, 2, 3 } -ErrorAction SilentlyContinue |
    Where-Object { $_.ProviderName -match 'Display|WHEA|dxg|Kernel-Power|BugCheck' })
foreach ($e in $ev) { Say "event: $($e.TimeCreated.ToString('HH:mm:ss')) $($e.ProviderName) $($e.Id) $(("$($e.Message)" -split "`n")[0])" }
Verdict ($ev.Count -eq 0) 'no display, WHEA or power event'
Say "`n$(if ($failed) { "$failed FAILED" } else { 'all PASS' }), files in $Out"
exit [int]($failed -gt 0)

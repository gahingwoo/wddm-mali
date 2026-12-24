# SPDX-License-Identifier: GPL-2.0
# Waits, with FurMark running, for the desktop to stand still for 150 ms and
# more, and saves what the driver recorded each time (docs/PERF.md, "Hunting
# a rare one"). Needs nobody there:
#
#   powershell -ExecutionPolicy Bypass -File hitch-hunt.ps1 -Minutes 60
#
# Run it elevated, in the desktop's session, screen on; from SSH through a
# scheduled task with /it and /rl highest. GpuTest's FurMark is started over
# and over (40 s each), so its start is watched as often as its running.
# No setting is changed; the recorder is off again at the end, unless it was
# on before.
param(
    [double]$Minutes = 60,
    [int]$Ms = 150,                 # a wait of this many ms is a hitch
    [string]$M5Test = 'C:\mali\m5test.exe',
    [string]$GpuTest = '',          # GpuTest.exe; empty: looked for
    [string]$Out = "C:\mali\hunt-$(Get-Date -f yyyyMMdd-HHmmss)",
    [int]$Timelines = 30,           # after so many files only summaries
    [switch]$NoLoad,                # the desktop at rest only
    [switch]$AnySession,            # tests/hitch-hunt only
    [string]$Devices = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI'      # tests/hitch-hunt only
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path $M5Test)) { throw "no $M5Test (artifact m3test-arm64)" }
if (-not $AnySession -and (Get-Process -Id $PID).SessionId -eq 0) {
    throw 'session 0 has no desktop: run this in the logged-in session (schtasks /create ... /it)'
}
if (-not $NoLoad -and -not $GpuTest) {
    $GpuTest = Get-ChildItem "$env:USERPROFILE\Desktop", "$env:USERPROFILE\Downloads", 'C:\mali', 'C:\qa' `
        -Filter GpuTest.exe -Recurse -Depth 2 -ErrorAction SilentlyContinue |
        Select-Object -First 1 -ExpandProperty FullName
    if (-not $GpuTest) { throw 'GpuTest.exe not found: give -GpuTest, or -NoLoad' }
}
New-Item -ItemType Directory -Force $Out | Out-Null
$log = "$Out\hunt.txt"
function Say($Text) { $Text | Tee-Object -FilePath $log -Append }
function M5 { & $M5Test @args | Where-Object { "$_" -notmatch '^adapter ' } | ForEach-Object { "$_" } }
function Captured { if ("$(M5 hitch count)" -match '(\d+) captured') { [int]$Matches[1] } else { 0 } }

$key = 'RKCP7410', 'RKCP7402', 'RKCP6402' | ForEach-Object { "$Devices\$_\0\Device Parameters" } |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $key) { throw 'no Mali display adapter' }
function Trace {
    $t = Get-ItemProperty "$key\maliwddm" -ErrorAction SilentlyContinue
    if ($t) { $t.PSObject.Properties | Where-Object Name -match '^(Csf|GpuDvfs|GpuTemp|Tdr[CD]|Build)' |
        ForEach-Object { "$($_.Name)=$($_.Value)" } }
}
$script:saved = 0
$script:hitches = 0
$script:guilty = @()
# What the driver kept, and what Windows was doing, then room for the next.
function Save {
    $n = Captured
    if ($n -eq 0) { return }
    $script:saved++
    $script:hitches += $n
    $file = '{0}\{1:d3}.txt' -f $Out, $script:saved
    $text = if ($script:saved -le $Timelines) { M5 hitch all } else { M5 hitch sum }
    M5 hitch clear | Out-Null
    $g = @([regex]::Matches(($text -join "`n"), '(?m)^\s+GUILTY: (.+), [\d.]+ ms of') | ForEach-Object { $_.Groups[1].Value })
    $script:guilty += $g
    @("saved $(Get-Date -f 'yyyy-MM-dd HH:mm:ss')", $text, '', '== trace', (Trace), '', '== processes',
        (Get-Process | Sort-Object CPU -Descending | Select-Object -First 15 |
            Format-Table Id, ProcessName, CPU, WorkingSet64, Threads -AutoSize | Out-String -Width 160),
        "free memory: $((Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory) KB") |
        ForEach-Object { $_ } | Set-Content -Encoding utf8 $file
    Say "  $(Get-Date -f HH:mm:ss)  $n hitch(es), $file$(if ($g) { ": $($g -join '; ')" })"
}

# The display does not go to sleep meanwhile.
Add-Type -Namespace Hunt -Name Power -MemberDefinition `
    '[System.Runtime.InteropServices.DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint f);'
[void][Hunt.Power]::SetThreadExecutionState([uint32]'0x80000003')

$was = "$(M5 hitch count)" -match 'recorder: on, waits of (\d+)'
$wasMs = if ($was) { $Matches[1] } else { 0 }
Say "hitch-hunt.ps1 $(Get-Date -f 'yyyy-MM-dd HH:mm:ss'), $Minutes min, $Ms ms"
$p = Get-ItemProperty $key -ErrorAction SilentlyContinue
Say ('settings: ' + (('TraceFlush', 'CsfWorkerPrio', 'G610Csg', 'CsfIsolate', 'GpuDvfs', 'GpuDvfsPreset',
    'G610ProcessAs', 'HwCursor', 'HitchMs' | ForEach-Object {
        "$_=$(if ($null -ne $p.$_) { $p.$_ } else { 'default' })" }) -join ' '))
$f = $null
$w = $null
$watch = "$Out\watch.txt"
$end = (Get-Date).AddMinutes($Minutes)
try {
    Say (M5 hitch on $Ms)
    Say (M5 hitch clear)
    if ("$(M5 hitch count)" -notmatch 'recorder: on') { throw 'the recorder did not start: not elevated, or an older driver' }
    $runs = 0
    while ((Get-Date) -lt $end) {
        # m5test watches for an hour at most at a time.
        if ($null -eq $w -or $w.HasExited) {
            if ($w -and (Test-Path $watch)) { Get-Content $watch | Add-Content "$Out\watch-all.txt" }
            $left = [math]::Max(10, [math]::Min(3600, [int]($end - (Get-Date)).TotalSeconds))
            $w = Start-Process $M5Test -ArgumentList "hitch watch $left $Ms" -PassThru -WindowStyle Hidden `
                -RedirectStandardOutput $watch
        }
        if (-not $NoLoad -and ($null -eq $f -or $f.HasExited)) {
            Start-Sleep 3
            $f = Start-Process $GpuTest -WorkingDirectory (Split-Path $GpuTest) -PassThru `
                -ArgumentList '/test=fur /width=1024 /height=640 /benchmark /benchmark_duration_ms=40000 /no_scorebox'
            $runs++
        }
        Start-Sleep 5
        Save
    }
    if (-not $w.WaitForExit(20000)) { $w | Stop-Process -Force }
    Start-Sleep 1
    Save
    Say "== $script:hitches hitch(es) of $Ms ms and more in $Minutes min, $runs FurMark run(s)"
    $script:guilty | Group-Object | Sort-Object Count -Descending | ForEach-Object { Say ('{0,4}  {1}' -f $_.Count, $_.Name) }
    $frames = @(Get-Content "$Out\watch-all.txt", $watch -ErrorAction SilentlyContinue |
        Where-Object { $_ -match 'max=([\d.]+) ms' } | ForEach-Object { [double]([regex]'max=([\d.]+)').Match($_).Groups[1].Value })
    if ($frames) { Say "longest frame of all: $(($frames | Measure-Object -Maximum).Maximum) ms" }
} catch {
    Say "STOPPED: $_"
} finally {
    if ($f -and -not $f.HasExited) { $f | Stop-Process -Force -ErrorAction SilentlyContinue }
    if ($w -and -not $w.HasExited) { $w | Stop-Process -Force -ErrorAction SilentlyContinue }
    if ($was) { M5 hitch on $wasMs | Out-Null } else { M5 hitch off | Out-Null }
    Say '== the driver, since it started'
    Say (Trace)
    [void][Hunt.Power]::SetThreadExecutionState([uint32]'0x80000000')
    Say "done $(Get-Date -f HH:mm:ss), $Out"
}

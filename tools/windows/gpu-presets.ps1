# SPDX-License-Identifier: GPL-2.0
# Compares the GPU clock presets (GpuDvfsPreset, docs/SETTINGS.md) on a
# board: the clock and temperature over time, frame pacing with a window
# moving, and GpuTest's FurMark score, for the preset the driver started
# with. The preset is read at adapter start, so each one is one reboot:
#
#   powershell -ExecutionPolicy Bypass -File gpu-presets.ps1 -Set 2   (then reboot)
#   powershell -ExecutionPolicy Bypass -File gpu-presets.ps1          (measures)
#   ... -Set 0, 1, 3 and measure each ...
#   powershell -ExecutionPolicy Bypass -File gpu-presets.ps1 -Compare
#
# -Set 0 to 3 turns GpuDvfs 1 on with that preset; -Off sets GpuDvfs 0
# (the fixed clock) and removes the preset. Run the measurement in the desktop's
# session with the screen on (from SSH: a scheduled task with /it), with
# nothing else running. Each run writes C:\mali\gpu-preset-<p>-<time>.txt;
# -Compare prints one line per file.
param(
    [int]$Set = -1,
    [switch]$Off,
    [switch]$Compare,
    [int]$IdleSec = 15,
    [int]$WindowSec = 30,
    [int]$FurSec = 60,
    [int]$CoolSec = 20,
    [string]$M5Test = 'C:\mali\m5test.exe',
    [string]$GpuTest = '',          # GpuTest.exe; empty: looked for
    [string]$Dir = 'C:\mali'
)
$ErrorActionPreference = 'Stop'

$dev = Get-PnpDevice -Class Display -PresentOnly | Where-Object { $_.InstanceId -match 'RKCP' } | Select-Object -First 1
if (-not $dev) { throw 'no RKCP display adapter' }
$key = "HKLM:\SYSTEM\CurrentControlSet\Enum\$($dev.InstanceId)\Device Parameters"

if ($Compare) {
    Get-ChildItem $Dir -Filter 'gpu-preset-*.txt' | Sort-Object LastWriteTime | ForEach-Object {
        $l = Select-String -Path $_.FullName -Pattern '^SUMMARY ' | Select-Object -Last 1
        if ($l) { "$($_.Name): $($l.Line.Substring(8))" }
    }
    exit 0
}
if ($Off) {
    New-ItemProperty $key -Name GpuDvfs -Value 0 -PropertyType DWord -Force | Out-Null
    Remove-ItemProperty $key -Name GpuDvfsPreset -ErrorAction SilentlyContinue
    'GpuDvfs 0 written (the fixed clock), GpuDvfsPreset removed. Reboot to apply.'
    exit 0
}
if ($Set -ge 0) {
    if ($Set -gt 3) { throw '-Set 0 (simple_ondemand), 1 performance, 2 balanced, 3 quiet' }
    New-ItemProperty $key -Name GpuDvfs -Value 1 -PropertyType DWord -Force | Out-Null
    New-ItemProperty $key -Name GpuDvfsPreset -Value $Set -PropertyType DWord -Force | Out-Null
    "GpuDvfs 1, GpuDvfsPreset $Set written. Reboot, then run this script without -Set."
    exit 0
}

if (-not (Test-Path $M5Test)) { throw "no $M5Test (artifact m3test-arm64)" }
if ((Get-Process -Id $PID).SessionId -eq 0) {
    throw 'session 0 has no desktop: run this in the logged-in session (schtasks /create ... /it)'
}
if (-not $GpuTest) {
    $GpuTest = Get-ChildItem "$env:USERPROFILE\Desktop", "$env:USERPROFILE\Downloads", 'C:\mali', 'C:\qa' `
        -Filter GpuTest.exe -Recurse -Depth 2 -ErrorAction SilentlyContinue |
        Select-Object -First 1 -ExpandProperty FullName
    if (-not $GpuTest) { throw 'GpuTest.exe not found: give -GpuTest' }
}

$trace = Get-ItemProperty "$key\maliwddm" -ErrorAction SilentlyContinue
$p = Get-ItemProperty $key
$preset = if ($null -ne $trace.GpuDvfsPreset) { $trace.GpuDvfsPreset } else { 'none' }
$dvfs = if ($null -ne $p.GpuDvfs) { $p.GpuDvfs } else { 'default' }
$stamp = Get-Date -f yyyyMMdd-HHmmss
$out = Join-Path $Dir "gpu-preset-$preset-$stamp.txt"
function Say($Text) { $Text | Tee-Object -FilePath $out -Append }

Say "gpu-presets.ps1 $(Get-Date -f 'yyyy-MM-dd HH:mm:ss'), driver build $($trace.Build)"
Say "settings: GpuDvfs=$dvfs GpuDvfsPreset=$(if ($null -ne $p.GpuDvfsPreset) { $p.GpuDvfsPreset } else { 'default' }); started with preset $preset, GpuDvfsOff=$($trace.GpuDvfsOff), steps $($trace.GpuDvfsSteps)"
if ("$($p.GpuDvfsPreset)" -ne '' -and "$($p.GpuDvfsPreset)" -ne "$preset") {
    Say 'WARNING: the setting differs from what the driver started with: reboot first'
}

# m5test temp <s> prints the temperature and node 0's clock once a second.
function StartSampler($Sec, $Name) {
    $f = Join-Path $env:TEMP "gpu-preset-$Name.txt"
    Remove-Item $f -ErrorAction SilentlyContinue
    $proc = Start-Process $M5Test -ArgumentList 'temp', $Sec -RedirectStandardOutput $f -NoNewWindow -PassThru
    @{ Proc = $proc; File = $f }
}
function ReadSampler($S) {
    if (-not $S.Proc.WaitForExit(15000)) { $S.Proc | Stop-Process -Force }
    $mhz = @(); $temp = @()
    foreach ($l in Get-Content $S.File -ErrorAction SilentlyContinue) {
        if ($l -match 'Temperature \d+ \(([\d.]+) C\)') { $temp += [double]$Matches[1] }
        if ($l -match 'node 0 NODEPERFDATA 0x0+: (\d+) MHz') { $mhz += [int]$Matches[1] }
    }
    $r = @{ Mhz = $mhz; Temp = $temp }
    $r.MeanMhz = if ($mhz.Count) { [math]::Round(($mhz | Measure-Object -Average).Average) } else { 'n/a' }
    $r.MaxMhz = if ($mhz.Count) { ($mhz | Measure-Object -Maximum).Maximum } else { 'n/a' }
    $r.MinMhz = if ($mhz.Count) { ($mhz | Measure-Object -Minimum).Minimum } else { 'n/a' }
    $r.MaxTemp = if ($temp.Count) { ($temp | Measure-Object -Maximum).Maximum } else { 'n/a' }
    $r
}
function Phase($Name, $R) {
    Say ("{0}: clock min/mean/max {1}/{2}/{3} MHz, temperature max {4} C, clock per second: {5}" -f $Name,
        $R.MinMhz, $R.MeanMhz, $R.MaxMhz, $R.MaxTemp, ($R.Mhz -join ' '))
}
function Switches { $t = Get-ItemProperty "$key\maliwddm" -ErrorAction SilentlyContinue; "$($t.GpuDvfsSwitches)" }

$sw0 = Switches
Say "== idle $IdleSec s"
$s = StartSampler $IdleSec 'idle'
Start-Sleep $IdleSec
$idle = ReadSampler $s
Phase 'idle' $idle

Say "== a window moving, $WindowSec s (m5test hitch watch)"
$s = StartSampler ($WindowSec + 2) 'window'
$watch = & $M5Test hitch watch $WindowSec 60 | Where-Object { "$_" -notmatch '^adapter ' } | ForEach-Object { "$_" }
$win = ReadSampler $s
$watch | ForEach-Object { Say "  $_" }
Phase 'window' $win
$fps = @(); $p95 = @(); $p99 = @(); $mx = @()
foreach ($l in $watch) {
    if ($l -match 'fps=([\d.]+) p50=([\d.]+) p95=([\d.]+) p99=([\d.]+) max=([\d.]+)') {
        $fps += [double]$Matches[1]; $p95 += [double]$Matches[3]; $p99 += [double]$Matches[4]; $mx += [double]$Matches[5]
    }
}
$late = ($watch | Select-String -Pattern 'gap\(s\) of' | Select-Object -Last 1)
$wfps = if ($fps.Count) { [math]::Round(($fps | Measure-Object -Average).Average, 1) } else { 'n/a' }
$wp95 = if ($p95.Count) { ($p95 | Measure-Object -Maximum).Maximum } else { 'n/a' }
$wp99 = if ($p99.Count) { ($p99 | Measure-Object -Maximum).Maximum } else { 'n/a' }
$wmax = if ($mx.Count) { ($mx | Measure-Object -Maximum).Maximum } else { 'n/a' }

Say "== GpuTest FurMark 1024x640, $FurSec s"
$log = Join-Path (Split-Path $GpuTest) '_geeks3d_gputest_log.txt'
Remove-Item $log -ErrorAction SilentlyContinue
$s = StartSampler ($FurSec + 5) 'furmark'
$f = Start-Process $GpuTest -WorkingDirectory (Split-Path $GpuTest) -PassThru `
    -ArgumentList "/test=fur /width=1024 /height=640 /benchmark /benchmark_duration_ms=$($FurSec * 1000) /no_scorebox"
if (-not $f.WaitForExit(($FurSec + 60) * 1000)) { $f | Stop-Process -Force }
$fur = ReadSampler $s
Phase 'furmark' $fur
$score = 'n/a'
foreach ($l in Get-Content $log -ErrorAction SilentlyContinue) {
    if ($l -match 'Score: *(\d+)') { $score = $Matches[1] }
}
Say "FurMark score: $score (from $log)"

Say "== cooling $CoolSec s"
$s = StartSampler $CoolSec 'cool'
Start-Sleep $CoolSec
$cool = ReadSampler $s
Phase 'cool' $cool
$sw1 = Switches

Say ("SUMMARY preset={0} idle_mhz={1} window_mhz={2} window_fps={3} window_p95_ms={4} window_p99_ms={5} window_max_ms={6} " +
     "furmark_score={7} furmark_mhz={8} temp_max_c={9} cool_mhz={10} switches={11}->{12} {13}") -f $preset,
    $idle.MeanMhz, $win.MeanMhz, $wfps, $wp95, $wp99, $wmax, $score, $fur.MeanMhz,
    (@($idle.MaxTemp, $win.MaxTemp, $fur.MaxTemp, $cool.MaxTemp) | Where-Object { $_ -ne 'n/a' } | Measure-Object -Maximum).Maximum,
    $cool.MeanMhz, $sw0, $sw1, $(if ($late) { $late.Line } else { '' })
Say "written: $out"

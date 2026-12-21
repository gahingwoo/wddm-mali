# SPDX-License-Identifier: GPL-2.0
# Finds rare desktop hitches (docs/PERF.md, "Hitches"): times DwmFlush with a
# small window moving, at rest and under GpuTest's FurMark, several times,
# and prints what the driver recorded around every long wait.
#
#   powershell -ExecutionPolicy Bypass -File hitch.ps1 -Runs 5
#
# Run it in the desktop's session, screen on, elevated or not. From SSH use
# a scheduled task with /it. The recorder needs no setting: m5test turns it
# on, and this script turns it off again unless it was on before.
param(
    [int]$Runs = 5,                 # FurMark runs, 40 s each
    [int]$Ms = 60,                  # a wait of this many ms is a hitch
    [string]$M5Test = 'C:\mali\m5test.exe',
    [string]$GpuTest = '',          # GpuTest.exe; empty: looked for
    [string]$Out = "C:\mali\hitch-$(Get-Date -f yyyyMMdd-HHmmss).txt",
    [switch]$NoLoad,                # the desktop at rest only
    [switch]$All                    # every timeline, not only the longest
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path $M5Test)) { throw "no $M5Test (artifact m3test-arm64)" }
if ((Get-Process -Id $PID).SessionId -eq 0) {
    throw 'session 0 has no desktop: run this in the logged-in session (schtasks /create ... /it)'
}
if (-not $NoLoad -and -not $GpuTest) {
    $GpuTest = Get-ChildItem "$env:USERPROFILE\Desktop", "$env:USERPROFILE\Downloads", 'C:\mali', 'C:\qa' `
        -Filter GpuTest.exe -Recurse -Depth 2 -ErrorAction SilentlyContinue |
        Select-Object -First 1 -ExpandProperty FullName
    if (-not $GpuTest) { throw 'GpuTest.exe not found: give -GpuTest, or -NoLoad' }
}
function Say($Text) { $Text | Tee-Object -FilePath $Out -Append }
function M5 { & $M5Test @args | Where-Object { "$_" -notmatch '^adapter ' } | ForEach-Object { "$_" } }

$key = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0\Device Parameters'
$was = [bool]((M5 hitch sum) -match 'recorder: on')
Say "hitch.ps1 $(Get-Date -f 'yyyy-MM-dd HH:mm:ss'), $Runs run(s), $Ms ms, driver build $((Get-ItemProperty "$key\maliwddm" -ErrorAction SilentlyContinue).Build)"
if (Test-Path $key) {
    $p = Get-ItemProperty $key
    Say ('settings: ' + (('TraceFlush', 'CsfWorkerPrio', 'G610Csg', 'CsfIsolate', 'GpuDvfs', 'HwCursor', 'VopGamma',
        'HdmiExtend', 'HdmiDuplicate', 'HitchMs' | ForEach-Object {
            "$_=$(if ($null -ne $p.$_) { $p.$_ } else { 'default' })" }) -join ' '))
}
Say (M5 hitch on $Ms)
Say (M5 hitch clear)
try {
    Say '== at rest'
    Say (M5 hitch watch 10 $Ms)
    if (-not $NoLoad) {
        for ($i = 1; $i -le $Runs; $i++) {
            Say "== FurMark 1024x640, run $i of $Runs, $(Get-Date -f HH:mm:ss)"
            $f = Start-Process $GpuTest -WorkingDirectory (Split-Path $GpuTest) -PassThru `
                -ArgumentList '/test=fur /width=1024 /height=640 /benchmark /benchmark_duration_ms=40000 /no_scorebox'
            Start-Sleep 8
            Say (M5 hitch watch 25 $Ms)
            if (-not $f.WaitForExit(40000)) { $f | Stop-Process -Force }
            Start-Sleep 3
        }
    }
    Say '== what was recorded'
    if ($All) { Say (M5 hitch all) } else { Say (M5 hitch) }
} finally {
    if (-not $was) { M5 hitch off | Out-Null }
}
# Written by the driver every 30 s: the longest since it started.
$t = Get-ItemProperty "$key\maliwddm" -ErrorAction SilentlyContinue
if ($t) { Say "since the driver started: CsfWakeMaxUs $($t.CsfWakeMaxUs), CsfWorkMaxMs $($t.CsfWorkMaxMs)" }
"written to $Out"

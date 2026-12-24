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
#
# -Open watches from before FurMark starts, through its window's opening,
# which the runs without it leave out (their first 8 s). -Slow turns the
# driver's slow-operation log on for the runs and prints dwm.exe's lines.
param(
    [int]$Runs = 5,                 # FurMark runs, 40 s each
    [int]$Ms = 60,                  # a wait of this many ms is a hitch
    [string]$M5Test = 'C:\mali\m5test.exe',
    [string]$GpuTest = '',          # GpuTest.exe; empty: looked for
    [string]$Out = "C:\mali\hitch-$(Get-Date -f yyyyMMdd-HHmmss).txt",
    [switch]$NoLoad,                # the desktop at rest only
    [switch]$Open,                  # watch FurMark start as well, 75 s a run
    [switch]$Slow,                  # and what dwm.exe did in every long frame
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

$key = 'RKCP7410', 'RKCP7402', 'RKCP6402' | ForEach-Object { "HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\$_\0\Device Parameters" } |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $key) { throw 'no Mali display adapter' }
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
$slowDir = 'C:\mali\slow'
$slowWas = (Test-Path $slowDir) -and -not (Test-Path "$slowDir\off")
$slowFrom = [Environment]::TickCount
$dwm = (Get-Process dwm | Where-Object SessionId -eq (Get-Process -Id $PID).SessionId | Select-Object -First 1).Id
try {
    if ($Slow) {
        New-Item -ItemType Directory -Force $slowDir | Out-Null
        Remove-Item "$slowDir\off" -ErrorAction SilentlyContinue
        # Read again within 10 s, by any call of dwm's.
        if (-not (Test-Path C:\mali\slow-ms)) { Set-Content -Encoding ascii C:\mali\slow-ms 5; $slowMs = $true }
        Start-Sleep 11
    }
    Say '== at rest'
    Say (M5 hitch watch 10 $Ms)
    if (-not $NoLoad) {
        for ($i = 1; $i -le $Runs; $i++) {
            Say "== FurMark 1024x640, run $i of $Runs, $(Get-Date -f HH:mm:ss)"
            if ($Open) {
                $log = Join-Path $env:TEMP "hitch-watch-$PID.txt"
                $w = Start-Process $M5Test -ArgumentList "hitch watch 75 $Ms" -PassThru -WindowStyle Hidden -RedirectStandardOutput $log
                Start-Sleep 3
            }
            $f = Start-Process $GpuTest -WorkingDirectory (Split-Path $GpuTest) -PassThru `
                -ArgumentList '/test=fur /width=1024 /height=640 /benchmark /benchmark_duration_ms=40000 /no_scorebox'
            if ($Open) {
                # When its window came and went, beside the times of the waits.
                $seen = $false
                while (-not $w.HasExited) {
                    if ($f.HasExited) {
                        if ($seen) { Say "  $(Get-Date -f HH:mm:ss.fff)  FurMark has ended"; $seen = $false }
                    } elseif (-not $seen) {
                        $f.Refresh()
                        if ($f.MainWindowHandle -ne [IntPtr]::Zero) {
                            Say "  $(Get-Date -f HH:mm:ss.fff)  FurMark's window is there"
                            $seen = $true
                        }
                    }
                    Start-Sleep -Milliseconds 50
                }
                Say (Get-Content $log | Where-Object { $_ -notmatch '^adapter ' })
                Remove-Item $log -ErrorAction SilentlyContinue
            } else {
                Start-Sleep 8
                Say (M5 hitch watch 25 $Ms)
            }
            if (-not $f.WaitForExit(40000)) { $f | Stop-Process -Force }
            Start-Sleep 3
        }
    }
    Say '== what was recorded'
    if ($All) { Say (M5 hitch all) } else { Say (M5 hitch) }
    if ($Slow) {
        Say "== dwm.exe's slow operations (first number: ms since boot)"
        $s = Get-Content "$slowDir\dwm.exe-$dwm.txt" -ErrorAction SilentlyContinue |
            Where-Object { $_ -match '^\s*(\d+) ' -and [uint32]$Matches[1] -ge [uint32]($slowFrom -band 0x7fffffff) }
        if ($s) { Say $s } else { Say "none: no $slowDir\dwm.exe-$dwm.txt, or nothing was slow" }
    }
} finally {
    if ($Slow -and -not $slowWas) { New-Item -ItemType File -Force "$slowDir\off" | Out-Null }
    if ($slowMs) { Remove-Item C:\mali\slow-ms -ErrorAction SilentlyContinue }
    if (-not $was) { M5 hitch off | Out-Null }
}
# Written by the driver every 30 s: the longest since it started.
$t = Get-ItemProperty "$key\maliwddm" -ErrorAction SilentlyContinue
if ($t) { Say "since the driver started: CsfWakeMaxUs $($t.CsfWakeMaxUs), CsfWorkMaxMs $($t.CsfWorkMaxMs)" }
"written to $Out"

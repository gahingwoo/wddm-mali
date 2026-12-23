# run.ps1 - tests tools/windows/hitch-hunt.ps1 without a board: an m5test
# that has two hitches to give, once, and a FurMark that ends after 8 s.
#
#   powershell -ExecutionPolicy Bypass -File tests/hitch-hunt/run.ps1
#
# SPDX-License-Identifier: GPL-2.0-only
$ErrorActionPreference = 'Continue'
$script = Join-Path $PSScriptRoot '..\..\tools\windows\hitch-hunt.ps1'
$shell = (Get-Process -Id $PID).Path
$work = Join-Path ([IO.Path]::GetTempPath()) "hitch-hunt-$PID"
$wrong = 0
function Check($Ok, [string]$What) { if ($Ok) { Write-Host "    ok    $What" } else { Write-Host "    WRONG $What"; $script:wrong++ } }
New-Item -ItemType Directory -Force $work | Out-Null

@'
@echo off
set S=%~dp0
echo %*>>"%S%calls.txt"
if "%2"=="on" echo on>"%S%on"
if "%2"=="off" del "%S%on" 2>nul
if "%2"=="clear" del "%S%held" 2>nul
if "%2"=="count" goto count
if "%2"=="watch" goto watch
if "%2"=="all" goto all
exit /b 0
:count
echo adapter 0x40000000, maliwddm
if not exist "%S%on" echo hitch recorder: off (m5test hitch on 60); 0 captures kept
if exist "%S%on" if exist "%S%held" echo hitch recorder: on, waits of 150 ms and more; 2 captured, 2 kept (the longest), 0 lost
if exist "%S%on" if not exist "%S%held" echo hitch recorder: on, waits of 150 ms and more; 0 captured, 0 kept (the longest), 0 lost
exit /b 0
:watch
echo held>"%S%held"
ping -n %3 127.0.0.1 >nul
echo  10 s: frames=595 fps=59.5 p50=16.6 p95=26.1 p99=30.4 max=312.5 ms
exit /b 0
:all
echo hitch 0: 312.5 ms, 100.0 s after boot (seen by m5test hitch watch)
echo   GUILTY: the worker was ready and not run, 250.0 ms of 312.5
echo hitch 1: 180.0 ms, 120.0 s after boot (seen by m5test hitch watch)
echo   GUILTY: dwm's work alone on the GPU, 90.0 ms of 180.0
'@ | Set-Content -Encoding ascii "$work\m5test.cmd"
@'
@echo off
echo %*>>"%~dp0gpu.txt"
ping -n 9 127.0.0.1 >nul
'@ | Set-Content -Encoding ascii "$work\GpuTest.cmd"

$t = & $shell -NoProfile -ExecutionPolicy Bypass -File $script -AnySession -Minutes 0.6 `
    -M5Test "$work\m5test.cmd" -GpuTest "$work\GpuTest.cmd" -Out "$work\out" 2>&1 | Out-String
$calls = Get-Content "$work\calls.txt"
$one = Get-Content "$work\out\001.txt" -Raw -ErrorAction SilentlyContinue
Check ($t -match '2 hitch\(es\) of 150 ms and more') 'both are counted'
Check ($t -match '1  the worker was ready and not run' -and $t -match "1  dwm's work alone on the GPU") 'and by step'
Check ($t -match 'longest frame of all: 312.5 ms') 'the longest frame'
Check ($one -match 'hitch 1: 180.0' -and $one -match 'free memory: \d+ KB' -and $one -match '== processes') 'the evidence is saved'
Check (-not (Test-Path "$work\out\002.txt")) 'once'
Check (@(Get-Content "$work\gpu.txt").Count -ge 2) 'FurMark is started again'
Check ($calls -contains 'hitch on 150') 'the recorder is turned on'
Check ("$($calls[-1])" -eq 'hitch off') 'and off at the end'
Check ($t -notmatch 'STOPPED') 'nothing went wrong'
if ($wrong) { Write-Host $t }
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
Write-Host $(if ($wrong) { "$wrong WRONG" } else { 'all as expected' })
exit ([int]($wrong -ne 0))

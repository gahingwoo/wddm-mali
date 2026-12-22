# run.ps1 - tests tools/windows/restart-leak.ps1 without a board: the whole
# script on the pretend board of mock.ps1, one leak at a time, and on
# Windows the real pool table.
#
#   powershell -ExecutionPolicy Bypass -File tests/restart-leak/run.ps1
#
# SPDX-License-Identifier: GPL-2.0-only
$ErrorActionPreference = 'Continue'      # the script's own stderr is not an error here
$script = Join-Path $PSScriptRoot '..\..\tools\windows\restart-leak.ps1'
$shell = (Get-Process -Id $PID).Path
$out = Join-Path ([IO.Path]::GetTempPath()) 'restart-leak-ci'
$wrong = 0
function Check($Ok, [string]$What) { if ($Ok) { Write-Host "    ok    $What" } else { Write-Host "    WRONG $What"; $script:wrong++ } }

$cases = @(
    @('flat', 0, 'PASS: nothing grew'), @('constant', 0, 'Mwhx: 1 allocations stay'), @('warm', 0, '16200 stay, no more each time'),
    @('kept', 0, 'kept for the next start  2 2 2'), @('lost', 1, 'left for good \(Fb_Lost\): 1'),
    @('flat', 0, 'screens  1920x1080, 3840x2160, before and after'), @('dark', 1, 'screens: 1920x1080, 3840x2160 before, 1024x1080, 3840x2160 now'),
    @('theirs', 0, 'pool DxgK \(not ours\) grew in every round'), @('pool', 1, 'pool Mlwd: 4 -> 12 allocations'),
    @('pages', 1, 'still holds: 32400 -> 97200'), @('maps', 1, 'mappings the driver still has: 4 -> 12'),
    @('handles', 1, 'handles of the System process: \+'), @('old', 1, 'older driver'), @('stuck', 1, 'round 6: the adapter did not stop'),
    @('none', 2, 'no Mali'))
foreach ($c in $cases) {
    Write-Host "== $($c[0])"
    $env:LEAK_CASE = $c[0]
    $t = & $shell -NoProfile -ExecutionPolicy Bypass -File $script -AllowBlackScreen -Out $out -Mock "$PSScriptRoot\mock.ps1" 2>&1 | Out-String
    $code = $LASTEXITCODE
    Check ($code -eq $c[1]) "exit code $($c[1]) (got $code)"
    Check ($t -match $c[2]) "it says: $($c[2])"
    if ($code -ne $c[1] -or $t -notmatch $c[2]) { Write-Host $t }
}
Write-Host '== without -AllowBlackScreen'
$env:LEAK_CASE = 'flat'
$t = & $shell -NoProfile -ExecutionPolicy Bypass -File $script -Out $out -Mock "$PSScriptRoot\mock.ps1" 2>&1 | Out-String
Check ($LASTEXITCODE -eq 2 -and $t -match 'AllowBlackScreen') 'it does not start'

if ($env:OS -eq 'Windows_NT') {
    Write-Host '== the pool table of this Windows'
    . $script
    $p = Read-Pool
    Check ($p.Count -gt 200) "$($p.Count) tags"
    $f = $p['File']
    Check ($f -and $f[2] -gt 100 -and $f[3] -gt 100 * $f[2]) "File: $($f -join ' ') (live and bytes, non-paged)"
    Check ((Read-SystemHandles) -gt 500) "System has $(Read-SystemHandles) handles"
}
Write-Host $(if ($wrong) { "$wrong WRONG" } else { 'all as expected' })
exit ([int]($wrong -ne 0))

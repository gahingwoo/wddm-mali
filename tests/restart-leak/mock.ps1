# mock.ps1 - a pretend board for tools/windows/restart-leak.ps1; the case is
# in $env:LEAK_CASE. SPDX-License-Identifier: GPL-2.0-only
$script:m = @{ off = $false; rounds = 0; calls = 0 }
function Get-MaliDevice { if ($env:LEAK_CASE -eq 'none') { return }; [pscustomobject]@{ id = 'MOCK'; chip = 'RK3588'; name = 'Mock'; status = 'OK'; problem = 0 } }
function Test-Admin { $true }
function Get-DriverInfo { [pscustomobject]@{ version = '1.2.3.4'; date = ''; inf = '' } }
function Get-WindowsInfo { '26300.1 26H2' }
function Get-DwmIds { 500 }
function Get-BootId { '7' }
function Pause-Sec([double]$s) { }
function Set-EnableTask { }
function Remove-EnableTask { }
function New-RunDirectory { }
function Get-DesktopUser { 'PC\u' }
function Invoke-Desk { }
function Get-Screens { $w = 1920; if ($env:LEAK_CASE -eq 'dark' -and $script:m.rounds) { $w = 1024 }
    [pscustomobject]@{ error = $null; screens = @([pscustomobject]@{ width = 3840; height = 2160 }, [pscustomobject]@{ width = $w; height = 1080 }) } }
function Set-AdapterState([string]$DevId, [bool]$On) {
    $script:m.off = -not $On
    if (-not $On) { $script:m.rounds++; if ($env:LEAK_CASE -eq 'stuck' -and $script:m.rounds -eq 6) { return 'the device is stuck' } }
    ''
}
function Read-Trace { $r = $script:m.rounds; $c = $env:LEAK_CASE
    $h = @{ GpuUp = 1; LeftPages = 0; LeftMaps = 0 }
    if ($c -eq 'pages') { $h.LeftPages = 8100 * $r }
    if ($c -eq 'warm') { $h.LeftPages = 8100 * [math]::Min($r, 2) }
    if ($c -eq 'kept') { $h.Fb_Kept = [math]::Min($r, 2); $h.Fb_Lost = 0; $h.LeftPages = 8101 * $h.Fb_Kept }
    if ($c -eq 'lost') { $h.Fb_Kept = 0; $h.Fb_Lost = [int]($r -eq 2) }
    if ($c -eq 'maps') { $h.LeftMaps = $r }
    if ($c -eq 'old') { $h.Remove('LeftPages'); $h.Remove('LeftMaps') }
    $h }
function Read-SystemHandles { $r = $script:m.rounds; $noise = @(0, 3, -2, 1, 4, -1, 2)[$r % 7]
    if ($env:LEAK_CASE -eq 'handles') { 5000 + $noise + 2 * $r } else { 5000 + $noise } }
function Read-Pool { $r = $script:m.rounds
    $d = New-Object 'System.Collections.Generic.Dictionary[string,System.Int64[]]'
    $d['File'] = [long[]]@(0, 0, (900 + $r % 3), 90000); $d['DxgK'] = [long[]]@($(if ($env:LEAK_CASE -eq 'theirs') { 100 + $r } else { 100 }), 6400, 0, 0)
    if ($env:LEAK_CASE -eq 'pool') { $d['Mlwd'] = [long[]]@(0, 0, $r, (128 * $r)) }
    if ($env:LEAK_CASE -eq 'constant') { $d['Mwhx'] = [long[]]@(0, 0, 1, 800000) }
    $d }

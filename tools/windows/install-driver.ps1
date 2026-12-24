# install-driver.ps1 - puts a display driver package into this Windows so that
# it takes over at the next restart, and restarts. In the package from CI:
#
#   install.cmd                 trust the certificate, stage, mark, restart
#   install.cmd -NoRestart      the same, and restart yourself, soon
#
# Never `pnputil /add-driver ... /install`, /restart-device or
# /disable-device for a display driver that is running: Windows then swaps it
# under dwm.exe, which can get stuck, and the next shutdown never ends
# (TaishanPi 3M, 2026-11-13; suspected again on 2026-12-25). Instead:
#
# 1. The certificates next to this script (*.cer) into Root and
#    TrustedPublisher.
# 2. pnputil /add-driver without /install: the package is in the driver
#    store, nothing is loaded.
# 3. ConfigFlags |= 0x20 (CONFIGFLAG_REINSTALL) on every device the INF names,
#    also one that is not there now. Only SYSTEM may write there: a task that
#    runs once does it. At the next start Windows holds the device back,
#    takes the newest package in the store and starts that.
# 4. shutdown /r after 30 seconds; shutdown /a stops that.
#
# Nothing is changed when test signing is off, when the INF's device is not
# there, or when the driver in use is newer than this one: Windows would keep
# that one (-Force goes on).
#
# -Inf takes another INF (tools/windows/m5-*.cmd). -Control, -Bin and
# -SkipSigning are for tests/install-driver.
#
# Exit: 0 done, 1 a step failed (no restart), 2 refused, nothing changed.
#
# SPDX-License-Identifier: GPL-2.0-only
param(
    [string]$Inf = '',
    [switch]$NoRestart,
    [switch]$Force,
    [switch]$SkipSigning,
    [string]$Control = 'HKLM:\SYSTEM\CurrentControlSet',
    [string]$Bin = '',
    [string]$MarkList = ''          # the SYSTEM task's half: see Set-Marks
)
$ErrorActionPreference = 'Stop'

# ---- as SYSTEM: the lines of MarkList are registry keys ----
if ($MarkList) {
    $out = @()
    try {
        foreach ($k in @(Get-Content -LiteralPath $MarkList | Where-Object { $_ })) {
            $old = 0
            $p = Get-ItemProperty -LiteralPath $k
            if ($p.PSObject.Properties['ConfigFlags']) { $old = [int]$p.ConfigFlags }
            Set-ItemProperty -LiteralPath $k -Name ConfigFlags -Value ($old -bor 0x20) -Type DWord
            $out += '{0}  ConfigFlags 0x{1:x} -> 0x{2:x}' -f $k, $old, [int](Get-ItemProperty -LiteralPath $k).ConfigFlags
        }
        $out += 'done'
    } catch { $out += "FAILED: $_" }
    $out | Set-Content -Encoding ascii "$MarkList.tmp"
    Move-Item -LiteralPath "$MarkList.tmp" "$MarkList.log" -Force
    exit 0
}

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$sys = Join-Path $env:SystemRoot 'System32'
# Windows 10 on Arm has only an x86 PowerShell, which sees SysWOW64 there.
if (-not [Environment]::Is64BitProcess -and (Test-Path "$env:SystemRoot\Sysnative")) { $sys = "$env:SystemRoot\Sysnative" }
if (-not $Bin) { $Bin = $sys }
function Tool([string]$Name) { foreach ($e in 'exe', 'cmd') { $f = Join-Path $Bin "$Name.$e"; if (Test-Path -LiteralPath $f) { return $f } }; throw "no $Name in $Bin" }
function Refuse([string]$Why) { Write-Host $Why; Write-Host 'Nothing was changed.'; exit 2 }
function Fail([string]$Why) { Write-Host $Why; Write-Host 'Not restarting.'; exit 1 }

if (-not $Inf) { $Inf = Join-Path $here 'driver\maliwddm.inf' }
if (-not (Test-Path -LiteralPath $Inf)) { Refuse "There is no $Inf. Unpack the whole package." }
$Inf = (Resolve-Path -LiteralPath $Inf).ProviderPath
$me = New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Refuse 'Run this as administrator.' }
if (-not $SkipSigning -and "$((Get-ItemProperty "$Control\Control").SystemStartOptions)" -notmatch '(^|\s)TESTSIGNING(\s|$)') {
    Refuse 'Test signing is off. Run this, restart, and start again:  bcdedit /set testsigning on'
}

# The INF: its version and the devices it is for.
$lines = @(Get-Content -LiteralPath $Inf | ForEach-Object { ($_ -replace ';.*$', '').Trim() } | Where-Object { $_ })
$ids = @($lines | ForEach-Object { [regex]::Matches($_, '(?i)ACPI\\[A-Z0-9_&]+') } | ForEach-Object { $_.Value.ToUpperInvariant() } | Sort-Object -Unique)
$new = $null
foreach ($l in $lines) {
    if ($l -match '^DriverVer\s*=\s*(\d+)/(\d+)/(\d+)\s*,\s*([\d.]+)') {
        $new = @((New-Object DateTime ([int]$Matches[3]), ([int]$Matches[1]), ([int]$Matches[2])), [version]$Matches[4])
    }
}
if (-not $ids -or -not $new) { Refuse "$Inf names no ACPI device or has no DriverVer." }
$text = '{0:yyyy-MM-dd} {1}' -f $new[0], $new[1]

$marks = @()
$same = 0
foreach ($id in $ids) {
    foreach ($k in @(Get-ChildItem -LiteralPath "$Control\Enum\$id" -ErrorAction SilentlyContinue)) {
        $key = "$Control\Enum\$id\$($k.PSChildName)"
        # What it runs now: the driver key the instance names.
        $was = 'no driver'
        $drv = $k.GetValue('Driver')
        $c = if ($drv) { Get-ItemProperty -LiteralPath "$Control\Control\Class\$drv" -ErrorAction SilentlyContinue }
        if ($c -and "$($c.DriverDate)" -match '^(\d+)-(\d+)-(\d+)$' -and $c.DriverVersion) {
            $old = @((New-Object DateTime ([int]$Matches[3]), ([int]$Matches[1]), ([int]$Matches[2])), [version]$c.DriverVersion)
            $was = '{0} {1:yyyy-MM-dd} {2}' -f $c.InfPath, $old[0], $old[1]
            # As Windows ranks two packages: the date, then the version.
            $order = if ($old[0] -ne $new[0]) { $old[0].CompareTo($new[0]) } else { $old[1].CompareTo($new[1]) }
            # Basic Display and the like are newer and rank lower: only ours counts.
            if ($c.InfPath -notlike 'oem*.inf') { $order = -1 }
            if ($order -gt 0 -and -not $Force) {
                Refuse "$id has a newer driver ($was) than this package ($text), and Windows would keep it. Remove that package first (pnputil /delete-driver $($c.InfPath)), or use a newer build of this one."
            }
            if ($order -eq 0) { $same++ }
        }
        Write-Host "$id\$($k.PSChildName): $was, gets $text"
        $marks += $key
    }
}
if (-not $marks) { Refuse "This Windows has no $($ids -join ', '): the board's firmware does not describe it." }
if ($same -eq $marks.Count -and -not $Force) { Write-Host 'This driver is installed already.'; exit 0 }

foreach ($cer in @(Get-ChildItem -LiteralPath $here -Filter *.cer)) {
    foreach ($store in 'Root', 'TrustedPublisher') {
        & (Tool certutil) -f -addstore $store $cer.FullName | Out-Null
        if ($LASTEXITCODE) { Fail "certutil $store $($cer.Name): exit $LASTEXITCODE" }
    }
}
$o = & (Tool pnputil) /add-driver $Inf
if ($LASTEXITCODE -notin 0, 3010) { $o | Out-Host; Fail "pnputil could not add the package: exit $LASTEXITCODE" }

# A folder only administrators can write to: SYSTEM runs what is in it.
$work = Join-Path $env:SystemRoot ('Temp\mali-install-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory $work | Out-Null
& "$sys\icacls.exe" $work /inheritance:r /grant '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-18:(OI)(CI)F' | Out-Null
if ($LASTEXITCODE) { Fail "icacls: exit $LASTEXITCODE" }
Copy-Item -LiteralPath $MyInvocation.MyCommand.Path "$work\mark.ps1"
$marks | Set-Content -Encoding ascii "$work\keys.txt"
$task = 'mali-install-mark'
$stop = $ErrorActionPreference
$ErrorActionPreference = 'Continue'     # schtasks warns on stderr
& "$sys\schtasks.exe" /create /tn $task /ru SYSTEM /sc once /st 00:00 /f `
    /tr "powershell -NoProfile -ExecutionPolicy Bypass -File $work\mark.ps1 -MarkList $work\keys.txt" 2>&1 | Out-Null
& "$sys\schtasks.exe" /run /tn $task 2>&1 | Out-Null
for ($i = 0; $i -lt 180 -and -not (Test-Path "$work\keys.txt.log"); $i++) { Start-Sleep -Milliseconds 500 }
& "$sys\schtasks.exe" /delete /tn $task /f 2>&1 | Out-Null
$ErrorActionPreference = $stop
if (Test-Path "$work\keys.txt.log") { Get-Content "$work\keys.txt.log" | ForEach-Object { Write-Host "  $_" } }
Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
foreach ($k in $marks) {
    if (-not ([int](Get-ItemProperty -LiteralPath $k).ConfigFlags -band 0x20)) { Fail "$k is not marked. The package is in the driver store, and the old driver stays." }
}

Write-Host ''
Write-Host 'The new driver starts at the next restart. Until then do not disable, enable or'
Write-Host 'restart the graphics device: Windows would swap the driver under the desktop.'
if ($NoRestart) { Write-Host 'Restart soon:  shutdown /r /t 0'; exit 0 }
Write-Host 'Windows restarts in 30 seconds. To stop that:  shutdown /a'
& (Tool shutdown) /r /t 30 /c 'The new graphics driver starts with this restart.'
if ($LASTEXITCODE) { Write-Host "shutdown: exit $LASTEXITCODE. Restart yourself." ; exit 1 }
exit 0

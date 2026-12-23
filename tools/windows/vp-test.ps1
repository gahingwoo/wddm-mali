# vp-test.ps1 - the video processor of UmdVideoProcessor 1 on the Mali, with
# nobody watching (docs/dev/VIDEO-PROCESSOR.md). Over SSH, as administrator:
#
#   powershell -ExecutionPolicy Bypass -File C:\mali\vp-test.ps1
#
# Needs vdectest.exe of the same Mesa run next to it. It sets
# UmdVideoProcessor and UmdVideo10Bit to 1, which programs started afterwards
# see (no restart), and always puts both back as they were:
#
#   1. vdectest --vp with the settings as they are: the default is unchanged
#   2. vdectest --vpnew: every blit read back and compared with a reference
#      in double precision, each case with its own limit
#   3. vdectest --vpbench: blits a second, with the old processor and the new
#
# If it is cut off (SSH lost, a crash), the values are in <Out>\before.json;
# the next start puts them back first, or  vp-test.ps1 -Restore  alone.
#
# Exit code: 0 PASS, 1 FAIL, 2 could not run.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param(
    [switch]$Restore,
    [string]$Out = 'C:\mali\vp-test',
    [string]$Exe = '',
    [ValidateRange(30, 3600)][int]$Seconds = 300,   # for each program, then it is stopped
    [string]$Adapter = 'hw',                        # CI: the driver's DLL
    [string]$Key = '',                              # CI: a key that stands for the adapter's
    [switch]$SkipOld,
    [switch]$Small
)
$ErrorActionPreference = 'Stop'
$names = 'UmdVideoProcessor', 'UmdVideo10Bit'
$log = Join-Path $Out 'result.txt'
$state = Join-Path $Out 'before.json'

function Say([string]$Text) { Write-Host $Text; Add-Content -LiteralPath $log -Value $Text -Encoding UTF8 }

function Get-Value([string]$Path, [string]$Name) {
    $k = Get-Item -LiteralPath $Path -ErrorAction SilentlyContinue
    if ($k -and $k.GetValueNames() -contains $Name) { return $k.GetValue($Name) }
    return $null
}

function Restore-Settings {
    if (-not (Test-Path -LiteralPath $state)) { return }
    $was = Get-Content -LiteralPath $state -Raw | ConvertFrom-Json
    foreach ($n in $names) {
        $v = $was.$n
        if ($null -eq $v) { Remove-ItemProperty -LiteralPath $was.Key -Name $n -Force -ErrorAction SilentlyContinue }
        else { New-ItemProperty -LiteralPath $was.Key -Name $n -Value $v -PropertyType DWord -Force | Out-Null }
        $now = Get-Value $was.Key $n
        if ("$now" -ne "$v") { throw "$n is '$now' and was '$v'" }
        Say "$n is back: $(if ($null -eq $v) { 'not set' } else { $v })"
    }
    Remove-Item -LiteralPath $state
}

# One program, its output into a file and the log; the exit code, or -1 when
# it had to be stopped.
function Invoke-Test([string]$Name, [string]$Options) {
    $f = Join-Path $Out "$Name.txt"
    $a = "`"$Adapter`" $Options"
    if ($Adapter -eq 'hw') { $a = "hw $Options" }
    $p = Start-Process -FilePath $Exe -ArgumentList $a -NoNewWindow -PassThru -RedirectStandardOutput $f -RedirectStandardError "$f.err"
    $null = $p.Handle      # or ExitCode stays empty
    if ($p.WaitForExit($Seconds * 1000)) { $p.WaitForExit(); $code = $p.ExitCode }
    else { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue; $code = -1 }
    Say "--- $Name ($Options): exit $code"
    Get-Content -LiteralPath $f | ForEach-Object { Say $_ }
    return $code
}

New-Item -ItemType Directory -Force $Out | Out-Null
if (-not $Restore) { Remove-Item -LiteralPath $log -ErrorAction SilentlyContinue }
Say "vp-test $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
$bad = @()
try {
    Restore-Settings
    if ($Restore) { Say 'nothing else to do'; exit 0 }

    if (-not $Exe) {
        $Exe = @($PSScriptRoot, 'C:\mali') | ForEach-Object { Join-Path $_ 'vdectest.exe' } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
        if (-not $Exe) { throw 'vdectest.exe is not next to this script' }
    }
    if ((Split-Path $Exe -Leaf) -ne 'vdectest.exe') { throw 'the driver goes by the name vdectest.exe' }
    if (-not $Key) {
        $dev = Get-PnpDevice -Class Display -PresentOnly | Where-Object { $_.InstanceId -match '^ACPI\\(RKCP7402|RKCP6402|RKCP7410)\\' } | Select-Object -First 1
        if (-not $dev) { throw 'no Mali display adapter' }
        $Key = "HKLM:\SYSTEM\CurrentControlSet\Enum\$($dev.InstanceId)\Device Parameters"
        $version = (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName DEVPKEY_Device_DriverVersion).Data
        Say "$($dev.InstanceId), driver $version"
    }
    if ((Get-Value $Key 'UmdVideo') -eq 0) { throw 'UmdVideo is 0: no video device' }
    $tdr = [int](Get-Value "$Key\maliwddm" 'TdrCount')

    $was = [ordered]@{ Key = $Key }
    foreach ($n in $names) { $was[$n] = Get-Value $Key $n }
    ConvertTo-Json $was | Set-Content -LiteralPath $state -Encoding UTF8

    $speed = '--vpbench'
    if ($Small) { $speed += ' --small' }
    New-ItemProperty -LiteralPath $Key -Name UmdVideo10Bit -Value 1 -PropertyType DWord -Force | Out-Null
    if (-not $SkipOld) {
        New-ItemProperty -LiteralPath $Key -Name UmdVideoProcessor -Value 0 -PropertyType DWord -Force | Out-Null
        if ((Invoke-Test 'old' '--vp') -ne 0) { $bad += 'the old processor (--vp)' }
        if ((Invoke-Test 'old-speed' $speed) -ne 0) { $bad += 'the old processor''s speed' }
    }
    New-ItemProperty -LiteralPath $Key -Name UmdVideoProcessor -Value 1 -PropertyType DWord -Force | Out-Null
    if ((Invoke-Test 'new' '--vpnew') -ne 0) { $bad += 'the pictures (--vpnew)' }
    if ((Invoke-Test 'new-speed' $speed) -ne 0) { $bad += 'the speed test' }

    $after = [int](Get-Value "$Key\maliwddm" 'TdrCount')
    Say "TdrCount $tdr before, $after after"
    if ($after -ne $tdr) { $bad += 'the GPU was reset' }
}
catch {
    Say "could not run: $_"
    $bad = $null
}
finally {
    try { Restore-Settings }
    catch { Say "the settings are NOT back ($_): $state has them"; if ($null -ne $bad) { $bad += 'the settings' } }
}
if ($null -eq $bad) { exit 2 }
if ($bad.Count) { Say "vp-test: FAIL ($($bad -join ', '))"; exit 1 }
Say 'vp-test: PASS'
exit 0

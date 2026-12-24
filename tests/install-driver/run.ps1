# run.ps1 - tests tools/windows/install-driver.ps1 without a board, as
# administrator: a pretend pnputil, certutil and shutdown that write down how
# they were called, and pretend devices in a registry key of its own that,
# like the real ones, only SYSTEM may write.
#
#   powershell -ExecutionPolicy Bypass -File tests/install-driver/run.ps1
#
# With -Package <folder> (the unpacked CI package, on a throw-away machine):
# the real one, with Windows' own pnputil and a device made for it under
# Enum; everything but the restart.
#
# SPDX-License-Identifier: GPL-2.0-only
param([string]$Package = '')
$ErrorActionPreference = 'Stop'
$tool = Join-Path $PSScriptRoot '..\..\tools\windows'
$shell = (Get-Process -Id $PID).Path
$wrong = 0
function Check($Ok, [string]$What) { if ($Ok) { Write-Host "    ok    $What" } else { Write-Host "    WRONG $What"; $script:wrong++ } }
function AsSystem([string]$Code) {
    $d = Join-Path $env:SystemRoot "Temp\mw-test-$([guid]::NewGuid().ToString('N'))"
    New-Item -ItemType Directory $d | Out-Null
    "try { $Code } catch { `"`$_`" | Set-Content $d\bad }; 'x' | Set-Content $d\done" | Set-Content -Encoding ascii "$d\s.ps1"
    $a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File $d\s.ps1"
    Register-ScheduledTask mw-test -Force -Action $a -Principal (New-ScheduledTaskPrincipal -UserId SYSTEM -RunLevel Highest) | Out-Null
    Start-ScheduledTask mw-test
    for ($i = 0; $i -lt 120 -and -not (Test-Path "$d\done"); $i++) { Start-Sleep -Milliseconds 500 }
    Unregister-ScheduledTask mw-test -Confirm:$false
    $bad = Get-Content "$d\bad" -ErrorAction SilentlyContinue
    Remove-Item $d -Recurse -Force
    if ($bad) { throw "as SYSTEM: $bad" }
}

if ($Package) {
    $dev = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410\0'
    $was = @(Get-ChildItem "$env:SystemRoot\INF" -Filter oem*.inf | ForEach-Object Name)
    AsSystem "New-Item -Force '$dev' | Out-Null; New-ItemProperty '$dev' -Name ConfigFlags -Value 0 -PropertyType DWord | Out-Null"
    & "$Package\install.cmd" -NoRestart -SkipSigning | Out-Host
    Check ($LASTEXITCODE -eq 0) "exit $LASTEXITCODE"
    Check ((Get-ItemProperty $dev).ConfigFlags -eq 0x20) 'the device is marked'
    $oem = @(Get-ChildItem "$env:SystemRoot\INF" -Filter oem*.inf | Where-Object { $was -notcontains $_.Name })
    Check ($oem.Count -eq 1 -and (Get-FileHash $oem[0].FullName).Hash -eq (Get-FileHash "$Package\driver\maliwddm.inf").Hash) 'the package is in the driver store'
    Check (-not (Get-Service maliwddm -ErrorAction SilentlyContinue)) 'and nothing of it is installed or running'
    Check (-not (Test-Path "$env:SystemRoot\System32\maliumd.dll")) 'nor copied to System32'
    foreach ($o in $oem) { pnputil /delete-driver $o.Name | Out-Null }
    AsSystem "Remove-Item 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7410' -Recurse -Force"
    Write-Host $(if ($wrong) { "$wrong WRONG" } else { 'all as expected' })
    exit ([int]($wrong -ne 0))
}

$work = Join-Path ([IO.Path]::GetTempPath()) "install-driver-$PID"
# A key for each world: what only SYSTEM may write, only SYSTEM can remove.
$root = "HKLM:\SOFTWARE\mw-install-test"
$worlds = 0
New-Item -ItemType Directory -Force "$work\bin", "$work\pkg\driver" | Out-Null
foreach ($n in 'pnputil', 'certutil', 'shutdown') {
    "@echo off`r`necho $n %*>>`"$work\calls.txt`"`r`nif exist `"$work\$n.fails`" exit /b 5`r`nexit /b 0" | Set-Content -Encoding ascii "$work\bin\$n.cmd"
}
Copy-Item "$tool\install.cmd", "$tool\install-driver.ps1" "$work\pkg"
'x' | Set-Content "$work\pkg\test.cer"
@'
[Version]
DriverVer = 12/20/2026,5.0.0.0 ; not ACPI\RKCP9999
[Standard]
%a% = Inst,ACPI\RKCP7402
%b% = Inst,ACPI\RKCP7410
'@ | Set-Content -Encoding ascii "$work\pkg\driver\maliwddm.inf"

# Devices: <id>\<instance> = driver version, '' for none.
function World([hashtable]$Devices, [string]$Options = ' TESTSIGNING  NOEXECUTE=OPTIN') {
    $script:worlds++
    $script:reg = "$root\$worlds"
    Remove-Item "$work\calls.txt", "$work\*.fails" -ErrorAction SilentlyContinue
    New-Item -Force "$reg\Control", "$reg\Enum\ACPI" | Out-Null
    New-ItemProperty "$reg\Control" -Name SystemStartOptions -Value $Options | Out-Null
    $n = 0
    foreach ($d in $Devices.Keys) {
        New-Item -Force "$reg\Enum\ACPI\$d" | Out-Null
        New-ItemProperty "$reg\Enum\ACPI\$d" -Name ConfigFlags -Value 0x400 -PropertyType DWord | Out-Null
        if ($Devices[$d]) {
            $inf, $date, $ver = $Devices[$d] -split ' '
            New-Item -Force "$reg\Control\Class\{c}\000$n" | Out-Null
            foreach ($v in @('InfPath', $inf), @('DriverDate', $date), @('DriverVersion', $ver)) { New-ItemProperty "$reg\Control\Class\{c}\000$n" -Name $v[0] -Value $v[1] | Out-Null }
            New-ItemProperty "$reg\Enum\ACPI\$d" -Name Driver -Value "{c}\000$n" | Out-Null
            $n++
        }
        # As Windows has it: administrators read, SYSTEM writes.
        $acl = New-Object Security.AccessControl.RegistrySecurity
        $acl.SetAccessRuleProtection($true, $false)
        foreach ($r in @('S-1-5-18', 'FullControl'), @('S-1-5-32-544', 'ReadKey,Delete')) {
            $acl.AddAccessRule((New-Object Security.AccessControl.RegistryAccessRule (New-Object Security.Principal.SecurityIdentifier $r[0]), $r[1], 'Allow'))
        }
        Set-Acl "$reg\Enum\ACPI\$d" $acl
    }
}
function Run([string]$More = '') {
    $ErrorActionPreference = 'Continue'
    $script:said = & cmd /c "`"$work\pkg\install.cmd`" -Control $reg -Bin `"$work\bin`" $More" 2>&1 | Out-String
    $script:code = $LASTEXITCODE
    $script:calls = @(Get-Content "$work\calls.txt" -ErrorAction SilentlyContinue)
}
function Flags([string]$D) { (Get-ItemProperty "$reg\Enum\ACPI\$D").ConfigFlags }

try {
    Write-Host '== an update'
    World @{ 'RKCP7402\0' = 'oem7.inf 12-10-2026 9.0.0.0'; 'RKCP7402\1' = ''; 'RKCP0383\0' = '' }
    Run
    Check ($code -eq 0) "exit $code"
    Check ((Flags 'RKCP7402\0') -eq 0x420 -and (Flags 'RKCP7402\1') -eq 0x420) 'every instance is marked, its other flags kept'
    Check ((Flags 'RKCP0383\0') -eq 0x400) 'another device is not'
    Check ($calls[0] -match '^certutil -f -addstore Root ' -and $calls[1] -match '^certutil -f -addstore TrustedPublisher ') 'the certificate first'
    Check ($calls[2] -match '^pnputil /add-driver .*maliwddm\.inf"?$' -and "$calls" -notmatch '/install|/restart-device|/disable-device') 'staged, not installed'
    Check ($calls.Count -eq 4 -and $calls[3] -match '^shutdown /r /t 30 ') 'then the restart'
    Check ($said -match 'do not disable') 'and what not to do before it'
    if ($wrong) { Write-Host $said; $calls | Out-Host }

    Write-Host '== -NoRestart, and a device without a driver'
    World @{ 'RKCP7410\0' = '' }
    Run '-NoRestart'
    Check ($code -eq 0 -and (Flags 'RKCP7410\0') -eq 0x420 -and "$calls" -notmatch 'shutdown') "exit $code, marked, no restart"

    Write-Host "== over Windows' own display driver, which is newer"
    World @{ 'RKCP7402\0' = 'display.inf 12-31-2026 10.0.0.0' }
    Run
    Check ($code -eq 0 -and (Flags 'RKCP7402\0') -eq 0x420) "exit $code"

    foreach ($c in @(
        @('a newer driver', @{ 'RKCP7402\0' = 'oem7.inf 12-21-2026 1.0.0.0' }, 'TESTSIGNING', 2, 'newer driver'),
        @('the same date, a newer version', @{ 'RKCP7402\0' = 'oem7.inf 12-20-2026 5.0.0.1' }, 'TESTSIGNING', 2, 'newer driver'),
        @('the same driver', @{ 'RKCP7402\0' = 'oem7.inf 12-20-2026 5.0.0.0' }, 'TESTSIGNING', 0, 'installed already'),
        @('no such device', @{ 'RKCP0383\0' = '' }, 'TESTSIGNING', 2, 'firmware does not'),
        @('test signing off', @{ 'RKCP7402\0' = '' }, 'NOTESTSIGNING', 2, 'testsigning on'))) {
        Write-Host "== $($c[0])"
        World $c[1] $c[2]
        Run
        Check ($code -eq $c[3] -and $said -match $c[4]) "exit $code, says why"
        Check (-not $calls -and (Flags @($c[1].Keys)[0]) -eq 0x400) 'nothing is changed'
    }

    Write-Host '== pnputil refuses the package'
    World @{ 'RKCP7402\0' = '' }
    'x' | Set-Content "$work\pnputil.fails"
    Run
    Check ($code -eq 1 -and (Flags 'RKCP7402\0') -eq 0x400 -and "$calls" -notmatch 'shutdown') "exit $code, not marked, no restart"
} finally {
    AsSystem "Remove-Item '$root' -Recurse -Force"
    Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Host $(if ($wrong) { "$wrong WRONG" } else { 'all as expected' })
exit ([int]($wrong -ne 0))

@echo off
rem m5-dod-test: replace malikm (or m1probe) with malidod, the display-only
rem driver, at the next reboot (install-driver.ps1, which has to be next to
rem this script). After it "m5-dod-test.cmd /check" records what the driver
rem reports. Run from an ADMINISTRATOR prompt. Output: m5-dod-out.txt here.
rem Run AFTER m3-test.cmd is done.
rem
rem If the screen stays black after the reboot: m5-dod-rescue.cmd from WinPE.
net session >nul 2>&1 || (echo Run this from an ADMINISTRATOR command prompt. & exit /b 1)
set HERE=%~dp0
set OUT=%HERE%m5-dod-out.txt
set KEY="HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7402\0\Device Parameters"
echo m5-dod-test %* %date% %time% > "%OUT%"
if /i "%~1"=="/check" goto check

echo == display adapters before >> "%OUT%"
pnputil /enum-devices /class Display >> "%OUT%" 2>&1

echo == removing malikm and m1probe, if installed >> "%OUT%"
powershell -NoProfile -Command ^
  "$d = pnputil /enum-drivers | Out-String; " ^
  "foreach ($b in ($d -split '\r?\n\r?\n')) { if ($b -match 'Original Name:\s+(m1probe|malikm)\.inf' -and $b -match 'Published Name:\s+(oem\d+\.inf)') { pnputil /delete-driver $Matches[1] /uninstall /force } }" >> "%OUT%" 2>&1

echo == staging malidod for the reboot >> "%OUT%"
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%install-driver.ps1" -Inf "%HERE%malidod\malidod.inf" -NoRestart >> "%OUT%" 2>&1
type "%OUT%"
echo.
echo REBOOT now, then run m5-dod-test.cmd /check.
pause
exit /b 0

:check
echo == device after install >> "%OUT%"
pnputil /enum-devices /instanceid "ACPI\RKCP7402\0" >> "%OUT%" 2>&1
echo == display adapters after >> "%OUT%"
pnputil /enum-devices /class Display >> "%OUT%" 2>&1
echo == driver registry values >> "%OUT%"
reg query %KEY% >> "%OUT%" 2>&1

type "%OUT%"
echo.
echo Move a window around for a few seconds, then run:
echo   reg query %KEY%
echo Presents should have grown. Results saved to %OUT%
pause

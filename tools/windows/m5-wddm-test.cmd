@echo off
rem m5-wddm-test: M5.2 steps (a)/(b) on the board. Stages maliwddm from this
rem stick to take the place of malidod (or whatever drives ACPI\RKCP7402) at
rem the next reboot: install-driver.ps1, which has to be next to this script.
rem After it run m5-wddm-check.cmd: m5test, the driver's trace. Output:
rem m5-wddm-out.txt here.
rem
rem Run from an ADMINISTRATOR prompt, ideally over RDP: maliwddm has no
rem user-mode driver yet, and what the desktop does without one is one of
rem the things this run measures. If Windows comes up black and RDP does
rem not work either, boot WinPE from this stick and run m5-wddm-rescue.cmd.
net session >nul 2>&1 || (echo Run this from an ADMINISTRATOR command prompt. & pause & exit /b 1)
set HERE=%~dp0
set OUT=%HERE%m5-wddm-out.txt
set DEV=ACPI\RKCP7402\0
set KEY="HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP7402\0\Device Parameters"
echo m5-wddm-test %date% %time% > "%OUT%"

echo == staging maliwddm for the reboot >> "%OUT%"
reg delete %KEY%\maliwddm /f >nul 2>&1
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%install-driver.ps1" -Inf "%HERE%maliwddm\maliwddm.inf" -NoRestart >> "%OUT%" 2>&1

echo == device >> "%OUT%"
pnputil /enum-devices /instanceid "%DEV%" >> "%OUT%" 2>&1

type "%OUT%"
echo.
echo Results saved to %OUT%
echo.
echo REBOOT now and run m5-wddm-check.cmd.
pause

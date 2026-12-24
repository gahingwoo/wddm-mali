@echo off
rem install.cmd - installs the driver in this folder at the next restart, and
rem restarts: install-driver.ps1, which says how. -NoRestart leaves the restart
rem to you. Run it as administrator.
rem
rem SPDX-License-Identifier: GPL-2.0-only
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install-driver.ps1" %*
exit /b %ERRORLEVEL%

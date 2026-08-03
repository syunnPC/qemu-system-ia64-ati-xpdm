@rem Copyright (C) 2026 syunnPC
@rem SPDX-License-Identifier: GPL-2.0-only
@echo off
cd /d %~dp0

qatiinst.exe cert qati-test.cer
if errorlevel 1 exit /b %errorlevel%

bcdedit.exe /set testsigning on >nul 2>&1

qatiinst.exe install qati.inf "PCI\VEN_1002&DEV_5046"
if errorlevel 1 exit /b %errorlevel%

echo Restart Windows to activate the display driver.
exit /b 0

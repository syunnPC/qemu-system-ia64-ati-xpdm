@rem Copyright (C) 2026 syunnPC
@rem SPDX-License-Identifier: GPL-2.0-only
@echo off
cd /d %~dp0

qatiinst.exe cert qati-test.cer
if errorlevel 1 exit /b %errorlevel%

if not exist "%SystemRoot%\System32\bcdedit.exe" goto install_driver
"%SystemRoot%\System32\bcdedit.exe" /set testsigning on
if errorlevel 1 exit /b %errorlevel%

:install_driver
if "%~1"=="" goto install_any
qatiinst.exe install qati.inf "%~1"
goto install_done

:install_any
qatiinst.exe install-any qati.inf

:install_done
if errorlevel 1 exit /b %errorlevel%

echo Restart Windows to activate the display driver.
exit /b 0

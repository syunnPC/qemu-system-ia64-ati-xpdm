@rem Copyright (C) 2026 syunnPC
@rem SPDX-License-Identifier: GPL-2.0-only
@echo off
cd /d %~dp0

sc.exe query qatimini
if errorlevel 1 exit /b %errorlevel%

reg.exe query "HKLM\SYSTEM\CurrentControlSet\Services\qatimini"
if errorlevel 1 exit /b %errorlevel%

set test_output=%TEMP%\qatitest.txt
qatitest.exe "%test_output%" %*
set test_status=%errorlevel%
type "%test_output%"
if not "%test_status%"=="0" exit /b %test_status%

echo QEMU ATI Rage128 XPDM service and accelerated drawing tests passed.
echo Results saved to %test_output%
exit /b 0

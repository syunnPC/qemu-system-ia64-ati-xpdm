@rem Copyright (C) 2026 syunnPC
@rem SPDX-License-Identifier: GPL-2.0-only
@echo off
cd /d %~dp0

sc.exe query qatimini
if errorlevel 1 exit /b %errorlevel%

reg.exe query "HKLM\SYSTEM\CurrentControlSet\Services\qatimini"
if errorlevel 1 exit /b %errorlevel%

echo QEMU ATI Rage128 XPDM service is installed.
exit /b 0

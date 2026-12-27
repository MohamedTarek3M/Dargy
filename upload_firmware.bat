@echo off
setlocal
title Dargy Firmware Upload Assistant
cd /d "%~dp0"

if "%~1"=="" (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\upload_wizard.ps1"
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\upload_wizard.ps1" -Action "%~1" -Target "%~2" -Token "%~3"
)

if errorlevel 1 (
    echo.
    pause
)
endlocal

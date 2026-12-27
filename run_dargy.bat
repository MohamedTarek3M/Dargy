@echo off
setlocal
title Dargy Hybrid Laptop Hub
cd /d "%~dp0"

where python >nul 2>nul
if errorlevel 1 (
    echo [ERROR] Python is not installed or not in PATH.
    pause
    exit /b 1
)

set "PORT=8090"
set "WS_PORT=8091"
set "ESP32_URL=http://172.16.147.12"
set "CAM_URL="
set "MODE=%~1"

if /i "%MODE%"=="sim" goto launch
if /i "%MODE%"=="esp32" (
    if not "%~2"=="" set "ESP32_URL=%~2"
    if not "%~3"=="" set "CAM_URL=%~3"
    goto launch
)

echo ========================================
echo   Dargy Hybrid Laptop Hub Launcher
echo ========================================
echo.
echo   [1] Simulation mode (no hardware needed)
echo   [2] ESP32 bridge mode (real hardware)
echo.
set "CHOICE="
set /p "CHOICE=Select mode [1/2, default 1]: "

if "%CHOICE%"=="2" (
    set "MODE=esp32"
    set /p "INPUT_ESP=Main ESP32 URL [%ESP32_URL%]: "
    if not "%INPUT_ESP%"=="" set "ESP32_URL=%INPUT_ESP%"
    set /p "CAM_URL=Optional ESP32-CAM URL (leave blank to auto-detect): "
) else (
    set "MODE=sim"
)

:launch
echo.
echo Starting Dargy Hub (mode=%MODE%) at http://127.0.0.1:%PORT% ...
start "" cmd /c "timeout /t 2 /nobreak >nul & start http://127.0.0.1:%PORT%"

if "%CAM_URL%"=="" (
    python -u -m services.laptop_hub.server --mode "%MODE%" --port "%PORT%" --ws-port "%WS_PORT%" --esp32-url "%ESP32_URL%"
) else (
    python -u -m services.laptop_hub.server --mode "%MODE%" --port "%PORT%" --ws-port "%WS_PORT%" --esp32-url "%ESP32_URL%" --cam-url "%CAM_URL%"
)

if errorlevel 1 (
    echo.
    echo [ERROR] Dargy Hub exited with an error.
    pause
)
endlocal

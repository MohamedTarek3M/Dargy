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

if /i "%MODE%"=="sim" (
    if not "%~2"=="" set "DARGY_CV_MODE=%~2"
    goto check_ai
)
if /i "%MODE%"=="esp32" (
    if not "%~2"=="" set "ESP32_URL=%~2"
    if not "%~3"=="" set "CAM_URL=%~3"
    if not "%~4"=="" set "DARGY_CV_MODE=%~4"
    goto check_ai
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

if "%CHOICE%"=="2" goto setup_esp32
set "MODE=sim"
goto select_ai

:setup_esp32
set "MODE=esp32"
echo.
echo   ESP32 Network Preset:
echo   [1] Auto mDNS - http://dargy.local (Router or Hotspot DHCP, default)
echo   [2] Static IP - http://172.16.147.12 (only if WIFI_IP_n is set)
echo   [3] Dargy-AP  - http://192.168.4.1 (fallback SoftAP)
echo   [4] Custom URL
echo.
set "NET_CHOICE="
set /p "NET_CHOICE=Select network preset [1-4, default 1]: "
if "%NET_CHOICE%"=="2" (
    set "ESP32_URL=http://172.16.147.12"
) else if "%NET_CHOICE%"=="3" (
    set "ESP32_URL=http://192.168.4.1"
) else if "%NET_CHOICE%"=="4" (
    set "INPUT_ESP="
    set /p "INPUT_ESP=Main ESP32 URL [%ESP32_URL%]: "
    if not "%INPUT_ESP%"=="" set "ESP32_URL=%INPUT_ESP%"
) else (
    set "ESP32_URL=http://dargy.local"
)
set /p "CAM_URL=Optional ESP32-CAM URL (leave blank to auto-detect): "

:select_ai
echo.
echo   Vision AI Mode:
echo   [1] Use .env default (recommended)
echo   [2] auto   - OpenCV/pHash ^> Gemini ^> Ollama
echo   [3] gemini - Gemini ^> Ollama ^> OpenCV/pHash
echo   [4] ollama - Offline AI: Ollama ^> OpenCV/pHash
echo   [5] local  - Offline only: OpenCV/pHash
echo.
set "AI_CHOICE="
set /p "AI_CHOICE=Select vision mode [1-5, default 1]: "
if "%AI_CHOICE%"=="2" set "DARGY_CV_MODE=auto"
if "%AI_CHOICE%"=="3" set "DARGY_CV_MODE=gemini"
if "%AI_CHOICE%"=="4" set "DARGY_CV_MODE=ollama"
if "%AI_CHOICE%"=="5" set "DARGY_CV_MODE=local"

:check_ai
set "AI_MODE=auto"
set "GEMINI_OK=no"
set "GEMINI_MODEL=gemini-3.8-flash"
set "OLLAMA_EN=no"
set "OLLAMA_URL=http://127.0.0.1:11434"
set "OLLAMA_MODEL=qwen2.5vl:3b"
set "OLLAMA_STATUS=disabled"

for /f "usebackq tokens=1,* delims==" %%A in (`python -c "from services import gemini_vision, ollama_vision; print('AI_MODE=' + gemini_vision.get_cv_mode()); print('GEMINI_OK=' + ('yes' if gemini_vision.is_configured() else 'no')); print('GEMINI_MODEL=' + gemini_vision.get_model()); print('OLLAMA_EN=' + ('yes' if ollama_vision.is_enabled() else 'no')); print('OLLAMA_URL=' + ollama_vision.get_base_url()); print('OLLAMA_MODEL=' + ollama_vision.get_model())" 2^>nul`) do (
    set "%%A=%%B"
)

if /i "%AI_MODE%"=="local" goto launch
if /i "%OLLAMA_EN%" NEQ "yes" goto launch

set "OLLAMA_STATUS=offline"
where curl.exe >nul 2>nul
if errorlevel 1 goto try_start_ollama
curl.exe -fsS --max-time 1 "%OLLAMA_URL%/api/tags" >nul 2>nul
if not errorlevel 1 (
    set "OLLAMA_STATUS=online"
    goto launch
)

:try_start_ollama
where ollama >nul 2>nul
if errorlevel 1 (
    set "OLLAMA_STATUS=not installed"
    goto launch
)
echo.
echo Starting local Ollama server in background for offline AI fallback...
start "Dargy Ollama" /min ollama serve
set "OLLAMA_STATUS=starting"
timeout /t 2 /nobreak >nul
where curl.exe >nul 2>nul
if not errorlevel 1 (
    curl.exe -fsS --max-time 2 "%OLLAMA_URL%/api/tags" >nul 2>nul
    if not errorlevel 1 set "OLLAMA_STATUS=online"
)

:launch
echo.
echo ========================================
echo   Dargy Mode   : %MODE%
if /i "%MODE%"=="esp32" echo   Main ESP32   : %ESP32_URL%
echo   Dashboard    : http://127.0.0.1:%PORT%
echo   Vision Mode  : %AI_MODE%
echo   Gemini Flash : %GEMINI_OK% (%GEMINI_MODEL%)
echo   Ollama       : %OLLAMA_STATUS% (%OLLAMA_MODEL%)
echo ========================================
echo.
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

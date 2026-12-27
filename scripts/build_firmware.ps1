param(
    [switch]$FlashMain,
    [switch]$FlashFsOnly,
    [switch]$FlashCam,
    [switch]$OtaCam,
    [switch]$BuildMainOnly,
    [switch]$BuildCamOnly,
    [switch]$SkipBuild,
    [string]$Port = "",
    [string]$CamIp = "",
    [string]$CamToken = "",
    [int]$Baud = 921600,
    [string]$ArduinoCli = "C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot

$MainBuildDir = "$Root\.arduino_build\main"
$CamBuildDir  = "$Root\.arduino_build\cam"
$MainBin      = "$MainBuildDir\main_controller.ino.bin"
$CamBin       = "$CamBuildDir\camera_controller.ino.bin"

$NeedMainBuild = -not $SkipBuild -and (
    $BuildMainOnly -or $FlashMain -or (-not $BuildCamOnly -and -not $FlashCam -and -not $OtaCam -and -not $FlashFsOnly)
)
$NeedCamBuild = -not $SkipBuild -and (
    $BuildCamOnly -or $FlashCam -or $OtaCam -or (-not $BuildMainOnly -and -not $FlashMain -and -not $FlashFsOnly)
)
$NeedDashboardPkg = $FlashMain -or $FlashFsOnly -or $NeedMainBuild

function Require-Tool {
    param([string]$Path, [string]$Name)
    if (-not $Path -or -not (Test-Path $Path)) {
        throw "Required tool '$Name' was not found. Make sure Arduino IDE with esp32:esp32 core is installed."
    }
}

function Invoke-FlashLittleFs {
    param([string]$TargetPort, [int]$UploadBaud)

    $MkLittleFs = Get-ChildItem "$env:LOCALAPPDATA\Arduino15\packages\esp32\tools\mklittlefs\*\mklittlefs.exe" -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
    $Esptool = Get-ChildItem "$env:LOCALAPPDATA\Arduino15\packages\esp32\tools\esptool_py\*\esptool.exe" -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName

    Require-Tool -Path $MkLittleFs -Name "mklittlefs.exe"
    Require-Tool -Path $Esptool -Name "esptool.exe"

    $PartCsv = "$MainBuildDir\partitions.csv"
    if (-not (Test-Path $PartCsv)) {
        $PartCsv = "$Root\firmware\main_controller\partitions.csv"
    }
    $SpiffsLine = Get-Content $PartCsv | Where-Object { $_ -match "^\s*spiffs\s*," } | Select-Object -First 1
    if (-not $SpiffsLine) {
        throw "Could not find 'spiffs' partition row in $PartCsv"
    }
    $Cols   = $SpiffsLine -split ","
    $Offset = $Cols[3].Trim()
    $Size   = $Cols[4].Trim()
    $FsBin  = "$MainBuildDir\littlefs.bin"

    New-Item -ItemType Directory -Force -Path $MainBuildDir | Out-Null
    Write-Host "  -> Building LittleFS image (offset=$Offset, size=$Size)..."
    & $MkLittleFs -c "$Root\firmware\main_controller\data" -b 4096 -p 256 -s ([Convert]::ToInt32($Size, 16)) $FsBin
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Write-Host "  -> Flashing LittleFS dashboard to $TargetPort..."
    & $Esptool --chip esp32 --port $TargetPort --baud $UploadBaud write_flash $Offset $FsBin
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($NeedMainBuild -or $NeedCamBuild -or $FlashMain -or $FlashCam) {
    Require-Tool -Path $ArduinoCli -Name "arduino-cli.exe"
}

if ($NeedDashboardPkg) {
    Write-Host "[Dashboard] Packaging gzipped web assets for LittleFS..."
    python "$Root\scripts\build_dashboard.py"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($NeedMainBuild) {
    Write-Host "[Main ESP32] Compiling firmware (1.5MB OTA x2 + 896KB LittleFS)..."
    & $ArduinoCli compile --fqbn esp32:esp32:esp32 --build-property upload.maximum_size=1572864 --build-path $MainBuildDir "$Root\firmware\main_controller" --warnings all
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($NeedCamBuild) {
    Write-Host "[ESP32-CAM] Compiling firmware (OTA-enabled min_spiffs partition)..."
    & $ArduinoCli compile --fqbn esp32:esp32:esp32cam:PartitionScheme=min_spiffs --build-path $CamBuildDir "$Root\firmware\camera_controller" --warnings all
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($FlashMain) {
    if (-not $Port) { throw "Specify -Port COMx when using -FlashMain" }
    if (-not (Test-Path $MainBin)) { throw "Main ESP32 binary not found at $MainBin. Run without -SkipBuild first." }

    Write-Host "[Upload Main ESP32] Flashing sketch to $Port..."
    & $ArduinoCli upload -p $Port --fqbn esp32:esp32:esp32 --input-dir $MainBuildDir "$Root\firmware\main_controller"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Invoke-FlashLittleFs -TargetPort $Port -UploadBaud $Baud
    Write-Host "[OK] Main ESP32 firmware and LittleFS web dashboard uploaded to $Port."
}

if ($FlashFsOnly) {
    if (-not $Port) { throw "Specify -Port COMx when using -FlashFsOnly" }
    Write-Host "[Upload Dashboard Only] Flashing LittleFS to $Port..."
    Invoke-FlashLittleFs -TargetPort $Port -UploadBaud $Baud
    Write-Host "[OK] LittleFS web dashboard uploaded to $Port."
}

if ($FlashCam) {
    if (-not $Port) { throw "Specify -Port COMx when using -FlashCam" }
    if (-not (Test-Path $CamBin)) { throw "ESP32-CAM binary not found at $CamBin. Run without -SkipBuild first." }

    Write-Host "[Upload ESP32-CAM] Flashing OTA-capable firmware to $Port..."
    & $ArduinoCli upload -p $Port --fqbn esp32:esp32:esp32cam:PartitionScheme=min_spiffs --input-dir $CamBuildDir "$Root\firmware\camera_controller"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "[OK] ESP32-CAM firmware uploaded to $Port."
}

if ($OtaCam) {
    if (-not $CamIp) { throw "Specify -CamIp <ip-address> when using -OtaCam" }
    if (-not (Test-Path $CamBin)) { throw "ESP32-CAM binary not found at $CamBin. Run without -SkipBuild first." }

    $CleanIp = $CamIp -replace "^https?://", "" -replace "/.*$", ""
    $Url = "http://$CleanIp/update"
    Write-Host "[OTA ESP32-CAM] Checking camera reachability at http://$CleanIp/health ..."
    try {
        $Health = Invoke-RestMethod -Uri "http://$CleanIp/health" -TimeoutSec 4
        Write-Host "  -> Camera online (ready=$($Health.camera_ready), free_heap=$($Health.free_heap) B)"
    } catch {
        throw "Could not reach ESP32-CAM at http://$CleanIp/health. Ensure laptop and camera are on the same Wi-Fi network."
    }

    Write-Host "[OTA ESP32-CAM] Uploading $CamBin to $Url ..."
    $CurlArgs = @("-sS", "--max-time", "120", "-w", "`nHTTP_STATUS:%{http_code}", "-F", "firmware=@$CamBin")
    if ($CamToken) {
        $CurlArgs += @("-H", "X-Device-Token: $CamToken")
    }
    $CurlArgs += $Url

    $CurlOut = (& curl.exe @CurlArgs 2>&1) -join "`n"
    $CurlExit = $LASTEXITCODE
    Write-Host $CurlOut
    if ($CurlExit -ne 0 -or $CurlOut -notmatch "HTTP_STATUS:200") {
        throw "Wireless OTA upload failed. Verify ESP32-CAM IP ($CleanIp), Wi-Fi connection, and CamToken."
    }

    Write-Host "[OTA ESP32-CAM] Waiting for camera to reboot and reconnect..."
    $BackOnline = $false
    Start-Sleep -Seconds 3
    for ($i = 1; $i -le 12; $i++) {
        try {
            $Check = Invoke-RestMethod -Uri "http://$CleanIp/health" -TimeoutSec 2
            if ($Check.ok) {
                $BackOnline = $true
                Write-Host "[OK] ESP32-CAM is back online after OTA (ready=$($Check.camera_ready), free_heap=$($Check.free_heap) B)." -ForegroundColor Green
                break
            }
        } catch {
            Start-Sleep -Seconds 1
        }
    }
    if (-not $BackOnline) {
        Write-Host "[WARN] Upload succeeded, but camera did not respond to /health within 15s. Check its LED or IP." -ForegroundColor Yellow
    }
}

Write-Host "Build/upload workflow completed cleanly."

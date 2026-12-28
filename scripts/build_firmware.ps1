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

function Generate-WifiSecretsHeader {
    $EnvPath = "$Root\.env"
    $OutPaths = @(
        "$Root\firmware\main_controller\src\config\secrets.h",
        "$Root\firmware\camera_controller\src\secrets.h"
    )
    $Vars = @{}

    if (Test-Path $EnvPath) {
        foreach ($line in Get-Content $EnvPath -Encoding UTF8) {
            $t = $line.Trim()
            if (-not $t -or $t.StartsWith("#")) { continue }
            $eq = $t.IndexOf("=")
            if ($eq -lt 1) { continue }
            $k = $t.Substring(0, $eq).Trim()
            $v = $t.Substring($eq + 1)
            if ($v.Length -ge 2 -and (($v.StartsWith('"') -and $v.EndsWith('"')) -or ($v.StartsWith("'") -and $v.EndsWith("'")))) {
                $v = $v.Substring(1, $v.Length - 2)
            }
            $Vars[$k] = $v
        }
    }

    $Entries = @()
    $Indices = $Vars.Keys | Where-Object { $_ -match "^WIFI_SSID_(\d+)$" } |
        ForEach-Object { [int]$Matches[1] } | Sort-Object -Unique

    foreach ($i in $Indices) {
        $Ssid = "$($Vars["WIFI_SSID_$i"])"
        if (-not $Ssid) { continue }
        $Pass = if ($Vars.ContainsKey("WIFI_PASS_$i")) { "$($Vars["WIFI_PASS_$i"])" } else { "" }
        $TypeRaw = if ($Vars.ContainsKey("WIFI_TYPE_$i")) { "$($Vars["WIFI_TYPE_$i"])".Trim().ToLower() } else { "router" }
        $IsHotspot = ($TypeRaw -eq "hotspot")
        $DefaultGw = if ($IsHotspot) { "172.16.147.1" } else { "192.168.1.1" }
        $Gateway = if ($Vars.ContainsKey("WIFI_GATEWAY_$i") -and $Vars["WIFI_GATEWAY_$i"]) { "$($Vars["WIFI_GATEWAY_$i"])".Trim() } else { $DefaultGw }
        $StaticIp = if ($Vars.ContainsKey("WIFI_IP_$i")) { "$($Vars["WIFI_IP_$i"])".Trim() } else { "" }
        $Subnet = "255.255.255.0"

        $EscSsid = $Ssid.Replace('\', '\\').Replace('"', '\"')
        $EscPass = $Pass.Replace('\', '\\').Replace('"', '\"')
        $HsBool  = if ($IsHotspot) { "true" } else { "false" }
        $Entries += "{`"$EscSsid`", `"$EscPass`", `"$StaticIp`", `"$Gateway`", `"$Subnet`", $HsBool}"
    }

    $Lines = @(
        "// Auto-generated from .env by scripts/build_firmware.ps1 (gitignored).",
        "#pragma once"
    )
    if ($Entries.Count -gt 0) {
        $Joined = $Entries -join ", "
        $Lines += ""
        $Lines += "#define DARGY_KNOWN_WIFIS { $Joined }"
        Write-Host "[WiFi] Generated secrets.h with $($Entries.Count) network(s) from .env."
    } else {
        Write-Host "[WiFi] No WIFI_SSID_* entries found in .env; generating empty secrets.h."
    }
    $ApPass = if ($Vars.ContainsKey("DARGY_AP_PASS")) { "$($Vars["DARGY_AP_PASS"])" } else { "" }
    if ($ApPass -and $ApPass.Length -ge 8) {
        $EscApPass = $ApPass.Replace('\', '\\').Replace('"', '\"')
        $Lines += "#define DARGY_DEFAULT_AP_PASS `"$EscApPass`""
        Write-Host "[WiFi] Configured Dargy-AP password from .env."
    } elseif ($ApPass) {
        Write-Host "[WiFi] Warning: DARGY_AP_PASS must be at least 8 characters for WPA2; ignoring." -ForegroundColor Yellow
    }

    $Content = ($Lines -join "`n") + "`n"
    $Utf8NoBom = [System.Text.UTF8Encoding]::new($false)
    foreach ($OutPath in $OutPaths) {
        [System.IO.File]::WriteAllText($OutPath, $Content, $Utf8NoBom)
    }
}

function Invoke-CompileWithProgress {
    param(
        [string]$Label,
        [string]$Exe,
        [string[]]$CliArgs
    )
    $OutFile = [System.IO.Path]::GetTempFileName()
    $ErrFile = [System.IO.Path]::GetTempFileName()
    try {
        $QuotedArgs = ($CliArgs | ForEach-Object {
            if ($_ -match '\s') { "`"$_`"" } else { $_ }
        }) -join ' '

        $Proc = Start-Process -FilePath $Exe -ArgumentList $QuotedArgs -NoNewWindow -PassThru `
            -RedirectStandardOutput $OutFile -RedirectStandardError $ErrFile
        $null = $Proc.Handle

        $Start = Get-Date
        $BarWidth = 24
        $Pos = 0
        $Dir = 1
        while (-not $Proc.HasExited) {
            $Elapsed = [int]((Get-Date) - $Start).TotalSeconds
            $Seg = 6
            $Bar = ""
            for ($i = 0; $i -lt $BarWidth; $i++) {
                if ($i -ge $Pos -and $i -lt ($Pos + $Seg)) { $Bar += "#" } else { $Bar += "-" }
            }
            Write-Host -NoNewline ("`r  [{0}] {1} ({2}s)   " -f $Bar, $Label, $Elapsed) -ForegroundColor Cyan
            $Pos += $Dir
            if ($Pos -le 0) { $Pos = 0; $Dir = 1 }
            elseif ($Pos -ge ($BarWidth - $Seg)) { $Pos = $BarWidth - $Seg; $Dir = -1 }
            Start-Sleep -Milliseconds 120
        }
        $Proc.WaitForExit()
        $Proc.Refresh()
        $ExitCode = if ($null -eq $Proc.ExitCode) { 1 } else { [int]$Proc.ExitCode }
        $Elapsed = [int]((Get-Date) - $Start).TotalSeconds
        $FullBar = "#" * $BarWidth
        if ($ExitCode -eq 0) {
            Write-Host ("`r  [{0}] {1} - done in {2}s   " -f $FullBar, $Label, $Elapsed) -ForegroundColor Green
            $OutText = Get-Content $OutFile -Raw -ErrorAction SilentlyContinue
            if ($OutText) {
                $Summary = ($OutText -split "`r?`n") | Where-Object { $_ -match "Sketch uses|Global variables" }
                foreach ($s in $Summary) { Write-Host "  $s" -ForegroundColor DarkGray }
            }
        } else {
            Write-Host ("`r  [{0}] {1} - FAILED in {2}s (exit {3})   " -f $FullBar, $Label, $Elapsed, $ExitCode) -ForegroundColor Red
            $OutText = Get-Content $OutFile -Raw -ErrorAction SilentlyContinue
            $ErrText = Get-Content $ErrFile -Raw -ErrorAction SilentlyContinue
            if ($OutText) { Write-Host $OutText }
            if ($ErrText) { Write-Host $ErrText -ForegroundColor Red }
            exit $ExitCode
        }
    } finally {
        Remove-Item $OutFile, $ErrFile -Force -ErrorAction SilentlyContinue
    }
}

if ($NeedMainBuild -or $NeedCamBuild -or $FlashMain -or $FlashCam) {
    Require-Tool -Path $ArduinoCli -Name "arduino-cli.exe"
}

if ($NeedMainBuild -or $NeedCamBuild) {
    Generate-WifiSecretsHeader
}

if ($NeedDashboardPkg) {
    Write-Host "[Dashboard] Packaging gzipped web assets for LittleFS..."
    python "$Root\scripts\build_dashboard.py"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($NeedMainBuild) {
    Write-Host "[Main ESP32] Compiling firmware (1.5MB OTA x2 + 896KB LittleFS)..."
    Invoke-CompileWithProgress -Label "Compiling Main ESP32" -Exe $ArduinoCli -CliArgs @(
        "compile", "--fqbn", "esp32:esp32:esp32",
        "--build-property", "upload.maximum_size=1572864",
        "--build-path", $MainBuildDir,
        "$Root\firmware\main_controller",
        "--warnings", "all"
    )
}

if ($NeedCamBuild) {
    Write-Host "[ESP32-CAM] Compiling firmware (OTA-enabled min_spiffs partition)..."
    Invoke-CompileWithProgress -Label "Compiling ESP32-CAM" -Exe $ArduinoCli -CliArgs @(
        "compile", "--fqbn", "esp32:esp32:esp32cam:PartitionScheme=min_spiffs",
        "--build-path", $CamBuildDir,
        "$Root\firmware\camera_controller",
        "--warnings", "all"
    )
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
    $CurlArgs = @("-sS", "--max-time", "120", "-H", "Expect:", "-w", "`nHTTP_STATUS:%{http_code}", "-F", "firmware=@$CamBin")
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

param(
    [string]$Action = "",
    [string]$Target = "",
    [string]$Token = ""
)

$ErrorActionPreference = "Stop"
$Root        = Split-Path -Parent $PSScriptRoot
$BuildScript = "$Root\scripts\build_firmware.ps1"
$StateFile   = "$Root\.dargy_local.json"
$MainBin     = "$Root\.arduino_build\main\main_controller.ino.bin"
$CamBin      = "$Root\.arduino_build\cam\camera_controller.ino.bin"
$MainSrcDir  = "$Root\firmware\main_controller"
$CamSrcDir   = "$Root\firmware\camera_controller"

function Load-LocalState {
    $Defaults = [ordered]@{
        main_port = ""
        main_ip   = "172.16.147.12"
        cam_port  = ""
        cam_ip    = ""
        cam_id    = "dargy-cam-1"
        cam_token = ""
        wifi_ssid = "Dargy-AP"
        wifi_pass = "NONE"
        gateway   = "172.16.147.1"
    }
    if (Test-Path $StateFile) {
        try {
            $Loaded = Get-Content $StateFile -Raw | ConvertFrom-Json
            foreach ($k in @($Defaults.Keys)) {
                if ($Loaded.PSObject.Properties.Name -contains $k -and $null -ne $Loaded.$k) {
                    $Defaults[$k] = "$($Loaded.$k)"
                }
            }
        } catch {
            # Ignore corrupted local cache
        }
    }
    return [PSCustomObject]$Defaults
}

function Save-LocalState {
    param($State)
    $State | ConvertTo-Json | Set-Content -Path $StateFile -Encoding UTF8
}

$State = Load-LocalState

function Get-SerialPortsInfo {
    $ByPort = @{}

    # 1. PnP Ports (most reliable for CH340 / CP210x / FTDI USB-UART bridges)
    try {
        $Pnp = Get-PnpDevice -Class Ports -Status OK -ErrorAction Stop
        foreach ($d in $Pnp) {
            if ($d.FriendlyName -match "\((COM\d+)\)") {
                $PortId = $Matches[1].ToUpper()
                $ByPort[$PortId] = [PSCustomObject]@{ Port = $PortId; Name = $d.FriendlyName }
            }
        }
    } catch {}

    # 2. Win32_SerialPort (adds any ports missed by PnP)
    try {
        $CimPorts = Get-CimInstance Win32_SerialPort -ErrorAction Stop
        foreach ($p in $CimPorts) {
            $PortId = "$($p.DeviceID)".ToUpper()
            if (-not $ByPort.ContainsKey($PortId)) {
                $ByPort[$PortId] = [PSCustomObject]@{ Port = $PortId; Name = $p.Name }
            }
        }
    } catch {}

    # 3. Registry fallback (catches virtual/driver COM ports not exposed to WMI/PnP)
    try {
        $Reg = Get-ItemProperty "HKLM:\HARDWARE\DEVICEMAP\SERIALCOMM" -ErrorAction SilentlyContinue
        if ($Reg) {
            foreach ($prop in $Reg.PSObject.Properties) {
                if ($prop.Name -notmatch "^PS") {
                    $PortId = "$($prop.Value)".ToUpper()
                    if (-not $ByPort.ContainsKey($PortId)) {
                        $Label = if ($prop.Name -match "BthModem") { "Bluetooth Serial" } else { $prop.Name }
                        $ByPort[$PortId] = [PSCustomObject]@{ Port = $PortId; Name = $Label }
                    }
                }
            }
        }
    } catch {}

    return ($ByPort.Values | Sort-Object { [int]($_.Port -replace '\D', '') })
}

function Select-ComPort {
    param([string]$BoardLabel, [string]$DefaultPort = "")
    Write-Host ""
    Write-Host "Available serial ports:" -ForegroundColor Cyan
    $Ports = @(Get-SerialPortsInfo)
    if ($Ports.Count -eq 0) {
        Write-Host "  (No COM ports detected. Plug in the board and check CH340 USB driver.)" -ForegroundColor Yellow
    } else {
        for ($i = 0; $i -lt $Ports.Count; $i++) {
            $Name = $Ports[$i].Name
            $Hint = if ($Name -notmatch "Bluetooth" -and $Name -match "CH340|CH341|CP210|FTDI|USB|UART|Serial") { "  <-- likely ESP32" } else { "" }
            $Def  = if ($DefaultPort -and $Ports[$i].Port -eq $DefaultPort) { "  [last used]" } else { "" }
            Write-Host ("  [{0}] {1}  -  {2}{3}{4}" -f ($i + 1), $Ports[$i].Port, $Name, $Hint, $Def)
        }
    }
    Write-Host ""
    $Prompt = if ($DefaultPort) {
        "Pick number or type COM port for $BoardLabel [default: $DefaultPort]"
    } else {
        "Pick number or type COM port for $BoardLabel"
    }
    $InputVal = (Read-Host $Prompt).Trim()
    if (-not $InputVal) { return $DefaultPort }
    if ($InputVal -match "^\d+$") {
        $Idx = [int]$InputVal - 1
        if ($Idx -ge 0 -and $Idx -lt $Ports.Count) {
            return $Ports[$Idx].Port
        }
    }
    return $InputVal.ToUpper()
}

function Get-LatestSourceTime {
    param([string]$Dir)
    $Files = Get-ChildItem $Dir -Recurse -File -Include "*.ino", "*.h", "*.cpp", "*.csv" -ErrorAction SilentlyContinue
    if (-not $Files) { return [DateTime]::MinValue }
    return ($Files | Sort-Object LastWriteTime -Descending | Select-Object -First 1).LastWriteTime
}

function Ask-SkipBuild {
    param([string]$BinPath, [string]$SrcDir, [string]$Label)
    if (-not (Test-Path $BinPath)) { return $false }

    $BinTime = (Get-Item $BinPath).LastWriteTime
    $SrcTime = Get-LatestSourceTime -Dir $SrcDir
    $BinStr  = $BinTime.ToString("yyyy-MM-dd HH:mm")

    Write-Host ""
    if ($SrcTime -gt $BinTime) {
        Write-Host "  Note: $Label source code changed after last build ($BinStr)." -ForegroundColor Yellow
        $Ans = (Read-Host "  Rebuild $Label now? [Y/n]").Trim()
        return ($Ans -match "^[Nn]")
    } else {
        Write-Host "  $Label build is up-to-date ($BinStr)." -ForegroundColor Green
        $Ans = (Read-Host "  Skip recompile and upload existing build? [Y/n]").Trim()
        return (-not $Ans -or $Ans -match "^[Yy]")
    }
}

function Invoke-BuildScript {
    param([hashtable]$Params)
    & $BuildScript @Params
    if ($LASTEXITCODE -ne 0) {
        throw "Build/upload step failed (exit code $LASTEXITCODE)."
    }
}

function Send-SerialCommand {
    param([string]$PortName, [string]$Command, [int]$WaitMs = 1800)
    $Serial = New-Object System.IO.Ports.SerialPort $PortName, 115200, "None", 8, "One"
    $Serial.ReadTimeout = 500
    $Serial.WriteTimeout = 2000
    $Serial.NewLine = "`n"
    $Serial.DtrEnable = $false
    $Serial.RtsEnable = $false
    try {
        $Serial.Open()
        Start-Sleep -Milliseconds 350
        # Drain boot noise if any
        try { [void]$Serial.ReadExisting() } catch {}
        $Serial.WriteLine($Command)
        $Deadline = (Get-Date).AddMilliseconds($WaitMs)
        $Output = ""
        while ((Get-Date) -lt $Deadline) {
            Start-Sleep -Milliseconds 120
            try { $Output += $Serial.ReadExisting() } catch {}
        }
        return $Output
    } finally {
        if ($Serial.IsOpen) { $Serial.Close() }
        $Serial.Dispose()
    }
}

function Try-ReadMainCredentials {
    param([string]$PortName)
    Write-Host ""
    Write-Host "[Pair] Reading CamToken & IP from Main ESP32 on $PortName ..." -ForegroundColor Cyan
    $Resp = Send-SerialCommand -PortName $PortName -Command "STATUS" -WaitMs 2000
    if ($Resp) { Write-Host $Resp.Trim() }

    $Found = $false
    if ($Resp -match "IP=([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+)") {
        $State.main_ip = $Matches[1]
        $Found = $true
    }
    if ($Resp -match "CamID=(\S+)") {
        $State.cam_id = $Matches[1]
    }
    if ($Resp -match "CamToken=([0-9a-fA-F]+)") {
        $State.cam_token = $Matches[1]
        $Found = $true
    }
    if ($Found) {
        Save-LocalState -State $State
        Write-Host "[OK] Saved Main IP=$($State.main_ip), CamID=$($State.cam_id), CamToken=$($State.cam_token)" -ForegroundColor Green
    } else {
        Write-Host "[WARN] Could not parse STATUS response. Ensure Main ESP32 is booted and not held in another Serial Monitor." -ForegroundColor Yellow
    }
    return $Found
}

function Try-DiscoverCamIpFromMain {
    param([string]$MainIp)
    $Candidates = @()
    if ($MainIp) { $Candidates += $MainIp }
    foreach ($Fallback in @("172.16.147.12", "192.168.4.1")) {
        if ($Candidates -notcontains $Fallback) { $Candidates += $Fallback }
    }
    foreach ($HostIp in $Candidates) {
        try {
            $CamStatus = Invoke-RestMethod -Uri "http://$HostIp/api/camera/status" -TimeoutSec 2
            if ($CamStatus.ip) {
                $State.main_ip = $HostIp
                return "$($CamStatus.ip)"
            }
        } catch {}
    }
    return ""
}

function Invoke-PairWizard {
    Write-Host ""
    Write-Host "=== Pair ESP32-CAM to Main ESP32 (Auto-Serial) ===" -ForegroundColor Cyan
    $MainPort = Select-ComPort -BoardLabel "Main ESP32 (or Enter to skip reading)" -DefaultPort $State.main_port
    if ($MainPort) {
        $State.main_port = $MainPort
        Save-LocalState -State $State
        [void](Try-ReadMainCredentials -PortName $MainPort)
    }

    if (-not $State.cam_token) {
        $State.cam_token = (Read-Host "Enter CamToken from Main ESP32").Trim()
        if (-not $State.cam_token) { Write-Host "Cancelled (no CamToken)."; return }
    }

    $SsidIn = (Read-Host "Wi-Fi SSID the ESP32-CAM should join [$($State.wifi_ssid)]").Trim()
    if ($SsidIn) { $State.wifi_ssid = $SsidIn }

    $PassPrompt = if ($State.wifi_ssid -eq "Dargy-AP") { "NONE" } else { $State.wifi_pass }
    $PassIn = (Read-Host "Wi-Fi password (type NONE for open AP) [$PassPrompt]").Trim()
    $State.wifi_pass = if ($PassIn) { $PassIn } else { $PassPrompt }

    $HostIn = (Read-Host "Main ESP32 IP [$($State.main_ip)]").Trim()
    if ($HostIn) { $State.main_ip = $HostIn }
    Save-LocalState -State $State

    $CamPort = Select-ComPort -BoardLabel "ESP32-CAM (mounted on ESP32-CAM-MB)" -DefaultPort $State.cam_port
    if (-not $CamPort) { Write-Host "Cancelled."; return }
    $State.cam_port = $CamPort
    Save-LocalState -State $State

    $Cmd = "SET_CAM $($State.wifi_ssid) $($State.wifi_pass) $($State.main_ip) $($State.cam_id) $($State.cam_token)"
    Write-Host "[Pair] Sending provisioning command to ESP32-CAM on $CamPort ..." -ForegroundColor Cyan
    $Out = Send-SerialCommand -PortName $CamPort -Command $Cmd -WaitMs 2500
    if ($Out) { Write-Host $Out.Trim() }

    if ($State.main_ip -eq "172.16.147.12") {
        $PinCam = (Read-Host "Also pin ESP32-CAM static IP to 172.16.147.13 (avoids clash with Main .12)? [Y/n]").Trim()
        if (-not $PinCam -or $PinCam -match "^[Yy]") {
            $IpOut = Send-SerialCommand -PortName $CamPort -Command "SET_CAM_IP 172.16.147.13 $($State.gateway) 255.255.255.0" -WaitMs 1800
            if ($IpOut) { Write-Host $IpOut.Trim() }
            $State.cam_ip = "172.16.147.13"
            Save-LocalState -State $State
        }
    }
    Write-Host "[OK] Provisioning sent. Wait ~5s for ESP32-CAM to join '$($State.wifi_ssid)'." -ForegroundColor Green
}

# Direct CLI shortcuts: upload_firmware.bat main COM7 | fs COM7 | cam COM8 | ota [ip] [token] | pair | build
if ($Action) {
    try {
        switch ($Action.ToLower()) {
            "main" {
                if (-not $Target) { $Target = Select-ComPort -BoardLabel "Main ESP32" -DefaultPort $State.main_port }
                if (-not $Target) { exit 1 }
                $State.main_port = $Target; Save-LocalState -State $State
                Invoke-BuildScript -Params @{ FlashMain = $true; Port = $Target }
                exit 0
            }
            "fs" {
                if (-not $Target) { $Target = Select-ComPort -BoardLabel "Main ESP32" -DefaultPort $State.main_port }
                if (-not $Target) { exit 1 }
                Invoke-BuildScript -Params @{ FlashFsOnly = $true; Port = $Target }
                exit 0
            }
            "cam" {
                if (-not $Target) { $Target = Select-ComPort -BoardLabel "ESP32-CAM" -DefaultPort $State.cam_port }
                if (-not $Target) { exit 1 }
                $State.cam_port = $Target; Save-LocalState -State $State
                Invoke-BuildScript -Params @{ FlashCam = $true; Port = $Target }
                exit 0
            }
            "ota" {
                $Ip  = if ($Target) { $Target } else { $State.cam_ip }
                $Tok = if ($Token)  { $Token }  else { $State.cam_token }
                if (-not $Ip) { $Ip = Try-DiscoverCamIpFromMain -MainIp $State.main_ip }
                if (-not $Ip) { throw "Provide camera IP: upload_firmware.bat ota <cam-ip> [CamToken]" }
                $State.cam_ip = $Ip; if ($Tok) { $State.cam_token = $Tok }; Save-LocalState -State $State
                Invoke-BuildScript -Params @{ OtaCam = $true; CamIp = $Ip; CamToken = $Tok }
                exit 0
            }
            "pair"  { Invoke-PairWizard; exit 0 }
            "build" { Invoke-BuildScript -Params @{}; exit 0 }
            default { Write-Host "Unknown action '$Action'. Use: main, fs, cam, ota, pair, or build."; exit 1 }
        }
    } catch {
        Write-Host "[ERROR] $($_.Exception.Message)" -ForegroundColor Red
        exit 1
    }
}

while ($true) {
    Write-Host ""
    Write-Host "=================================================" -ForegroundColor Cyan
    Write-Host "        Dargy Firmware Upload Assistant       " -ForegroundColor Cyan
    Write-Host "=================================================" -ForegroundColor Cyan
    Write-Host "  [1] Main ESP32 (USB: firmware + dashboard)"
    Write-Host "  [2] Main ESP32 Dashboard Only (USB: fast)"
    Write-Host "  [3] ESP32-CAM (USB: first upload / recovery)"
    Write-Host "  [4] ESP32-CAM (Wireless OTA over Wi-Fi)"
    Write-Host "  [5] Pair ESP32-CAM <-> Main ESP32 (Auto-Serial)"
    Write-Host "  [6] Build All Only (no upload)"
    Write-Host "  [7] List Serial COM Ports"
    Write-Host "  [0] Exit"
    if ($State.cam_ip -or $State.main_port -or $State.cam_port) {
        $SavedMain  = if ($State.main_port) { $State.main_port } else { "-" }
        $SavedCam   = if ($State.cam_port)  { $State.cam_port }  else { "-" }
        $SavedCamIp = if ($State.cam_ip)    { $State.cam_ip }    else { "-" }
        Write-Host ("  Saved: Main={0}  Cam={1}  CamIP={2}" -f $SavedMain, $SavedCam, $SavedCamIp) -ForegroundColor DarkGray
    }
    Write-Host ""
    $Choice = (Read-Host "Select option [0-7]").Trim()

    try {
        switch ($Choice) {
            "1" {
                $Port = Select-ComPort -BoardLabel "Main ESP32" -DefaultPort $State.main_port
                if (-not $Port) { Write-Host "Cancelled."; continue }
                $State.main_port = $Port; Save-LocalState -State $State
                $Skip = Ask-SkipBuild -BinPath $MainBin -SrcDir $MainSrcDir -Label "Main ESP32"
                Invoke-BuildScript -Params @{ FlashMain = $true; SkipBuild = $Skip; Port = $Port }
                $ReadNow = (Read-Host "Read & save CamToken + IP from Main ESP32 now? [Y/n]").Trim()
                if (-not $ReadNow -or $ReadNow -match "^[Yy]") {
                    [void](Try-ReadMainCredentials -PortName $Port)
                }
            }
            "2" {
                $Port = Select-ComPort -BoardLabel "Main ESP32" -DefaultPort $State.main_port
                if (-not $Port) { Write-Host "Cancelled."; continue }
                $State.main_port = $Port; Save-LocalState -State $State
                Invoke-BuildScript -Params @{ FlashFsOnly = $true; Port = $Port }
            }
            "3" {
                $Port = Select-ComPort -BoardLabel "ESP32-CAM (ESP32-CAM-MB)" -DefaultPort $State.cam_port
                if (-not $Port) { Write-Host "Cancelled."; continue }
                $State.cam_port = $Port; Save-LocalState -State $State
                $Skip = Ask-SkipBuild -BinPath $CamBin -SrcDir $CamSrcDir -Label "ESP32-CAM"
                Invoke-BuildScript -Params @{ FlashCam = $true; SkipBuild = $Skip; Port = $Port }
                if ($State.cam_token) {
                    $PairNow = (Read-Host "Auto-pair ESP32-CAM with saved Main ESP32 credentials now? [Y/n]").Trim()
                    if (-not $PairNow -or $PairNow -match "^[Yy]") {
                        $Cmd = "SET_CAM $($State.wifi_ssid) $($State.wifi_pass) $($State.main_ip) $($State.cam_id) $($State.cam_token)"
                        $Out = Send-SerialCommand -PortName $Port -Command $Cmd -WaitMs 2500
                        if ($Out) { Write-Host $Out.Trim() }
                        Write-Host "[OK] Provisioning sent!" -ForegroundColor Green
                    }
                } else {
                    Write-Host "Next: Run option [5] to pair ESP32-CAM with Main ESP32." -ForegroundColor Green
                }
            }
            "4" {
                $AutoIp = Try-DiscoverCamIpFromMain -MainIp $State.main_ip
                $DefIp = if ($AutoIp) { $AutoIp } elseif ($State.cam_ip) { $State.cam_ip } else { "" }
                $IpPrompt = if ($DefIp) { "Enter ESP32-CAM IP [default: $DefIp]" } else { "Enter ESP32-CAM IP (e.g. 192.168.4.2)" }
                $Ip = (Read-Host $IpPrompt).Trim()
                if (-not $Ip) { $Ip = $DefIp }
                if (-not $Ip) { Write-Host "Cancelled."; continue }

                $TokPrompt = if ($State.cam_token) { "Enter CamToken [Enter to use saved token]" } else { "Enter CamToken (blank if none)" }
                $Tok = (Read-Host $TokPrompt).Trim()
                if (-not $Tok) { $Tok = $State.cam_token }

                $State.cam_ip = $Ip
                if ($Tok) { $State.cam_token = $Tok }
                Save-LocalState -State $State

                $Skip = Ask-SkipBuild -BinPath $CamBin -SrcDir $CamSrcDir -Label "ESP32-CAM"
                Invoke-BuildScript -Params @{ OtaCam = $true; SkipBuild = $Skip; CamIp = $Ip; CamToken = $Tok }
            }
            "5" {
                Invoke-PairWizard
            }
            "6" {
                Invoke-BuildScript -Params @{}
            }
            "7" {
                $Ports = @(Get-SerialPortsInfo)
                Write-Host ""
                if ($Ports.Count -eq 0) {
                    Write-Host "No serial COM ports detected." -ForegroundColor Yellow
                } else {
                    $Ports | Format-Table -AutoSize
                }
            }
            "0" {
                exit 0
            }
            default {
                Write-Host "Invalid option. Enter a number from 0 to 7." -ForegroundColor Yellow
            }
        }
    } catch {
        Write-Host ""
        Write-Host "[ERROR] $($_.Exception.Message)" -ForegroundColor Red
        Write-Host "Tip (USB upload): Hold BOOT/IO0, tap RST, release IO0, and retry." -ForegroundColor Yellow
    }
}

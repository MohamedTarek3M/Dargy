param(
    [ValidateSet("sim", "esp32")]
    [string]$Mode = "sim",
    [string]$Esp32Url = "http://192.168.4.1",
    [string]$CamUrl = "",
    [int]$Port = 8090,
    [int]$WsPort = 8091
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root

$ArgsList = @("-u", "-m", "services.laptop_hub.server", "--mode", $Mode, "--port", "$Port", "--ws-port", "$WsPort", "--esp32-url", $Esp32Url)
if ($CamUrl) {
    $ArgsList += @("--cam-url", $CamUrl)
}

Write-Host "Starting Dargy Hybrid Laptop Hub (mode=$Mode) at http://127.0.0.1:$Port ..."
python @ArgsList

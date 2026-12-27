# Dargy Installation, Build, Flashing & Troubleshooting Guide

This guide covers building and flashing both ESP32 boards, uploading the LittleFS dashboard filesystem, provisioning Wi-Fi & camera credentials, and troubleshooting common hardware issues.

---

## 1. Prerequisites

- **Arduino IDE 2.x** (installed with **`esp32:esp32` Core `2.0.7`**) — includes bundled `arduino-cli.exe`, `xtensa-esp32-elf-gcc`, `mklittlefs`, and `esptool`.
- **Python 3.10+** (only needed on your development PC to package `.gz` dashboard assets and run host unit tests; **not** needed during Dargy operation).
- **USB Cables & Drivers**: CH340 USB-C driver for the Main ESP32 and Micro-USB cable for the `ESP32-CAM-MB` programming shield.

---

## 2. Easy One-Click Upload Workflow (Recommended)

Double-click **[upload_firmware.bat](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/upload_firmware.bat)** in the project root. It auto-detects COM ports, lets you reuse existing compiled `.bin` files, and guides you through:

1. **Main ESP32 (USB)** — compiles & flashes firmware + LittleFS dashboard, then optionally reads & saves `CamToken` + IP automatically
2. **Main ESP32 Dashboard Only (USB)** — fast LittleFS-only refresh (no C++ recompile)
3. **ESP32-CAM (USB)** — first-time / recovery upload over `ESP32-CAM-MB` with OTA `min_spiffs` partition, then optionally auto-pairs using saved credentials
4. **ESP32-CAM (Wireless OTA)** — auto-discovers camera IP from Main ESP32, uploads `camera_controller.ino.bin` to `http://<cam-ip>/update`, and verifies the camera reboots back online
5. **Pair ESP32-CAM <-> Main ESP32 (Auto-Serial)** — reads `STATUS` from Main ESP32 and sends `SET_CAM` to ESP32-CAM automatically (saved locally in git-ignored `.dargy_local.json`)

Direct command shortcuts:
```bat
upload_firmware.bat main COM3
upload_firmware.bat fs COM3
upload_firmware.bat cam COM4
upload_firmware.bat pair
upload_firmware.bat ota
```

---

## 3. Manual Step-by-Step Build & Flash

### Step 1: Package Dashboard Assets into LittleFS Data Folder
```powershell
python scripts/build_dashboard.py
```
This compresses `dashboard/src/*` into `firmware/main_controller/data/www/*.gz` (~12.6 KB total).

### Step 2: Compile Both Firmwares (`arduino-cli` or Arduino IDE)
Run our helper script:
```powershell
powershell -ExecutionPolicy Bypass -File scripts/build_firmware.ps1
```
Or manually with `arduino-cli`:
```powershell
$cli = "C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
& $cli compile --fqbn esp32:esp32:esp32 --build-property upload.maximum_size=1572864 --build-path .arduino_build\main firmware\main_controller
& $cli compile --fqbn esp32:esp32:esp32cam --build-path .arduino_build\cam firmware\camera_controller
```

> **Partition Layout (`firmware/main_controller/partitions.csv`)**:
> - `app0` / `app1`: `1.5 MB` (`0x180000`) each (OTA-ready)
> - `spiffs` (LittleFS): `896 KB` (`0xE0000`, offset `0x310000`)
>
> **Arduino IDE GUI Settings (ESP32-CAM)**:
> - Board: `AI Thinker ESP32-CAM`
> - Partition Scheme: **`Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)`** *(required for wireless OTA updates!)*

### Step 3: Flash Main ESP32 Firmware & Upload LittleFS Dashboard
1. Flash firmware via Arduino IDE (`Upload`) or:
   ```powershell
   & $cli upload -p COM3 --fqbn esp32:esp32:esp32 --input-dir .arduino_build\main firmware\main_controller
   ```
2. Upload `firmware/main_controller/data` to the LittleFS (`spiffs`) partition (`0x310000` offset, `0xE0000` size in `partitions.csv`):
   - Using Arduino IDE LittleFS Uploader plugin, OR via `mklittlefs.exe` + `esptool.exe` (automated in `scripts/build_firmware.ps1 -FlashMain -Port COM3`).

### Step 4: Flash ESP32-CAM via ESP32-CAM-MB
1. Mount the ESP32-CAM onto the `ESP32-CAM-MB` Micro-USB shield (verify OV2640 24-pin ribbon orientation).
2. Connect Micro-USB, select COM port, upload `firmware/camera_controller/camera_controller.ino`.
   - If auto-reset fails, hold the **`IO0` (BOOT)** button on `ESP32-CAM-MB`, tap **`RST`**, then release `IO0`.

### Wireless OTA Updates for ESP32-CAM (After First USB Upload)
Once flashed once with `Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)`, you never need to remove the ESP32-CAM from the drawer:
- **Browser OTA**: Open `http://<esp32-cam-ip>/update`, enter your `CamToken` (if set), select `.arduino_build/cam/camera_controller.ino.bin`, and click **Upload & Reboot**.
- **Arduino IDE OTA**: Select **Tools → Port → `dargy-cam at <ip>`**, click **Upload**, and enter your `CamToken` when prompted for the password.

---

## 3. Initial Provisioning (No Hardcoded Secrets)

1. Open Serial Monitor at **115200 baud** on the **Main ESP32**:
   - Run `STATUS` to print the auto-generated `CamID` (`dargy-cam-1`), `CamToken`, and current IP.
   - Optionally configure home/lab Wi-Fi via:
     ```text
     SET_WIFI YourNetworkSSID YourWifiPassword
     ```
   - Or connect a phone/PC directly to the `Dargy-AP` hotspot -> browse to `http://192.168.4.1` -> open **Settings** -> configure STA Wi-Fi.
2. Open Serial Monitor at **115200 baud** on the **ESP32-CAM**:
   - Provision it using the exact SSID, Main ESP32 IP (or `192.168.4.1` for AP direct mode), and `CamToken` from step 1:
     ```text
     SET_CAM Dargy-AP NONE 192.168.4.1 dargy-cam-1 <CamToken>
     ```
     *(Replace `Dargy-AP NONE 192.168.4.1` with your router SSID, password, and Main ESP32 LAN IP if using STA mode.)*

---

## 4. Hardware Simulation Mode (Bench Testing Without Sensors)

1. Enable via Serial (`SIM_ON`) or Dashboard **Settings -> Simulation Mode**.
2. A warning banner `[SIM]` appears on both the ST7789 TFT and web dashboard.
3. Inject weight/open/disconnect states on **Sensor Monitor** or via `POST /api/sim/state`.
4. Disable with `SIM_OFF` before using real hardware!

---

## 5. Troubleshooting

| Symptom | Likely Cause | Fix |
|---|---|---|
| **ESP32-CAM `Brownout detector was triggered`** | Insufficient `5 V` rail current or thin breadboard wires (MB102 overload) | Bypass MB102; feed `5.00 V` directly from XL4015 with `470–1000 µF + 100 nF` capacitors right across ESP32-CAM `5V/GND` |
| **Main ESP32 shows `NO CELL` / `DISCONNECTED`** | HX711 `DT/SCK` swapped, loose wire in drag chain, or missing `E-` to `GND` on green PCB | Verify `DT -> GPIO 34`, `SCK -> GPIO 32`, `3.3 V` logic safety, and multimeter continuity between `E-` and `GND` |
| **Weight drifts or reads `BAD ADC`** | 5 V `DOUT` saturating input, noisy power, or ungrounded shield | Power HX711 `VDD` at `3.3 V` (or add `10k/20k` divider on `DOUT`), keep load-cell wires away from XL4015 inductor |
| **ST7789 stays white or blank** | Unsoldered header contact, missing `CS` config, or wrong `3.3 V` supply | Verify solder joints on 8-pin header, check `GPIO 18/23/5/26/25/27`, set `TFT_CS = -1` if board lacks CS |
| **LEDs stay dimly lit at boot** | Missing `10 kΩ` Gate-to-GND pull-down on IRLZ44Z | Install `10 kΩ` pull-downs on `GPIO 13` and `GPIO 4` gates and `220 Ω` series gate resistors |
| **Dashboard loads fallback "LittleFS assets not uploaded" page** | Only sketch binary was flashed, not LittleFS data image | Run `scripts/build_dashboard.py` and flash LittleFS image to the `spiffs` partition offset |

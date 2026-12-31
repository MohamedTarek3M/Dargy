# Dargy — Smart Storage and Inventory Management System

Dargy is a self-contained, local-first automated smart storage drawer system built around a **Main ESP32** (primary controller, embedded HTTP/WebSocket backend, and static web dashboard host) and an **ESP32-CAM** (wireless OV2640 camera node).

**No Windows PC, Raspberry Pi, cloud subscription, or Node.js runtime is required after deployment.** Phones, tablets, and computers connect directly to the Main ESP32 over local Wi-Fi (STA) or its built-in hotspot (AP).

---

## Key Capabilities

- **Standalone ESP32 Host**: Serves the complete HTML5/CSS3/JS dashboard, REST API, and real-time WebSocket updates directly from ESP32 LittleFS.
- **Drawer Sensing (Current Build)**: Debounced magnetic reed switch (`MC-38` in BOM). *(5 kg straight-bar load cell / HX711 weight sensing is currently disabled/not used.)*
- **Automated Illumination**: Two IRLZ44Z MOSFET banks driving 12× 5 mm white straw-hat LEDs via PWM with auto-timeout. *(No local TFT display is used in the current build.)*
- **Wireless Visual Capture**: Dedicated ESP32-CAM with a **standard OV2640** camera module capturing stabilized drawer snapshots and uploading JPEGs to the Main ESP32 over Wi-Fi.
- **Honest Inventory & Recognition Engine**: Weight-based single-type quantity estimation with unit-weight profiles, uncertainty flagging, manual verification workflow, bounded event history, and optional external CV sidecar support (gracefully offline-tolerant).
- **Multi-Drawer Extensible**: Phase 1 ships a single physical drawer (`drawer-1`) while storing drawer-keyed records and reserving `I2C` (`GPIO 21/22`) and `UART/TWAI` (`GPIO 16/17`) expansion pins.
- **Hardware Simulation Mode**: Isolated simulation mode for testing firmware logic and the dashboard without attached physical sensors, explicitly labeled in all telemetry, TFT screens, and UI banners.

---

## Hardware Safety Alert (Read Before Powering On)

Review [Hardware Connections & Validation](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/hardware_connections.md) before wiring power:

1. **Missing 3S BMS & Charger**: The 3× 18650 battery holder listed in the BOM does **not** include a 3S BMS or 3S CC/CV Li-ion charger. **Do not** run or charge 3S 18650 cells without a balanced 3S BMS and fuse.
2. **Power Distribution (XL4015 vs MB102)**: Do **not** power ESP32 + ESP32-CAM + 12 LEDs from an MB102 linear regulator fed by 12.6 V (it will overheat/brownout). Configure the **XL4015 buck converter to `5.0 V`** (verified by multimeter) and feed `5.0 V` directly through WAGO distribution blocks with bulk decoupling caps (`470–1000 µF` + `100 nF`) near the ESP32-CAM.
3. **Battery Monitoring**: No battery voltage divider or current sensor is in the BOM; firmware reports `power.monitoring_available = false` and never invents a battery percentage.

---

## Repository Layout

```text
Smart-Storage-and-Inventory-Management-System-Project/
├── firmware/
│   ├── main_controller/        # Main ESP32 Arduino sketch, HAL, backend, static LittleFS data
│   └── camera_controller/      # ESP32-CAM OV2640 firmware
├── dashboard/                  # Uncompressed frontend source (packaged into main_controller/data/*.gz)
├── services/                   # Optional off-device external CV service (never required)
├── tests/                      # Native C++ unit tests + Python API/asset/integration pytest suites
├── documentation/              # Architecture, hardware wiring, API, storage, networking, calibration
└── scripts/                    # Dashboard gzip build, host test runners, firmware build helpers
```

---

## Documentation Index

- [Project Components List (Bill of Materials)](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/components.md)
- [System Architecture](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/architecture.md)
- [Hardware Connections & Electrical Validation](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/hardware_connections.md)
- [Persistent Storage & Data Schemas](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/storage.md)
- [REST API & WebSocket Specification](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/api.md)
- [Networking & Wi-Fi Provisioning](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/networking.md)
- [Sensor Calibration & Quantity Estimation](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/calibration.md)
- [Installation, Build, Flashing & Troubleshooting](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/installation.md)
- [Optional External Vision Sidecar](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/services/vision_sidecar/README.md)
- [Hybrid Mode (Standalone ESP32 + Laptop Hub)](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/documentation/hybrid_mode.md)

---

## Toolchain Target

- **Toolchain Target**:
  - **ESP32 Arduino Core**: `esp32:esp32` `2.0.7` (compatible with Arduino IDE 2.x and `arduino-cli`)
  - **Zero fragile external library setup**: Core firmware targets stock ESP32 Arduino Core 2.0.7 APIs (`WiFi`, `WebServer`, `HTTPClient`, `ESPmDNS`, `LittleFS`, `Preferences`, `SPI`, `esp_camera`) plus self-contained drivers for HX711, ST7789 (172×320 line-buffered SPI), JSON, and WebSocket transport.
  - **Host Testing**: MSYS2 `g++` (C++17) + `Python 3` (`pytest`).

---

## Dashboard Interactive Demo (No Hardware Required)

To preview and test the exact dashboard UI locally with simulated telemetry, live WebSocket updates, and Pillow-rendered simulated OV2640 snapshots:

```powershell
python scripts/demo_dashboard_server.py --port 8090 --ws-port 8091
```

Then open `http://127.0.0.1:8090` in your browser. All values are explicitly flagged `simulation_mode = true` and `source = "simulated"`.

---

## Quick Launchers (Windows)

- **Upload Firmware (Main ESP32 + ESP32-CAM USB / Wireless OTA):** double-click [upload_firmware.bat](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/upload_firmware.bat)
- **Run Hybrid Laptop Hub (Sim or ESP32 bridge):** double-click [run_dargy.bat](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/run_dargy.bat)

---

## License

Copyright (c) 2026 Mohamed Tarek. **All Rights Reserved.**

This project is proprietary and may not be copied, modified, distributed, or used without prior written permission. See [LICENSE](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/LICENSE) for details.

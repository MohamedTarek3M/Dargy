# Dargy System Architecture

## 1. Architectural Overview

Dargy separates responsibilities cleanly across two microcontrollers and optional client/vision endpoints:

1. **Main ESP32 (`firmware/main_controller`)** — Primary system owner:
   - Acquires and filters load-cell weights and drawer reed-switch transitions.
   - Controls drawer LED PWM lighting and local 1.47" ST7789 SPI TFT display.
   - Executes the drawer-event & inventory reconciliation state machine.
   - Persists configuration (`NVS` / `Preferences`) and structured records/images (`LittleFS`).
   - Hosts the static web dashboard (`/`), REST API (`/api/*`), and real-time WebSocket stream (`/ws`).
   - Coordinates image capture commands and JPEG reception with the ESP32-CAM.

2. **ESP32-CAM (`firmware/camera_controller`)** — Dedicated camera node:
   - Initializes the 24-pin wide-angle 160° OV2640 sensor using PSRAM framebuffers.
   - Connects over Wi-Fi to the Main ESP32 (router LAN or Main ESP32 SoftAP).
   - Registers and sends periodic health heartbeats (`POST /api/devices/telemetry`).
   - Captures JPEGs only after drawer motion settles, avoiding blur and redundant captures.
   - Uploads JPEGs via `POST /api/camera/upload` (`multipart/form-data`) with bounded retry on transient network drops.

3. **Client Browsers** — Zero-install dashboard UI:
   - Phones, tablets, and desktops connect directly to `http://dargy.local` or the Main ESP32 IP (`192.168.4.1` in AP mode).
   - Receive live updates via WebSocket with automatic HTTP polling fallback.

4. **Optional External Vision Service (`services/vision_sidecar`)** — Strictly decoupled:
   - If configured and reachable, the Main ESP32 (or browser workflow) may request external image classification.
   - Core operation, sensing, storage, and dashboard access never block or fail when external vision is disabled or unreachable.

---

## 2. Main ESP32 Concurrency & Task Model

ESP32 provides two Xtensa cores running FreeRTOS under Arduino Core `2.0.7`. Blocking sensor acquisition inside HTTP handlers or blocking HTTP handling during 100 ms HX711 cycles causes missed switch edges, browser timeouts, and watchdog resets.

```text
+-------------------------------------------------------------------+
| Core 0: SensorTask (High-cadence non-blocking acquisition)        |
|  - Polls HX711 DOUT readiness (no 100 ms blocking pulseIn/delay)  |
|  - 5-sample median filter + configurable EMA low-pass filter      |
|  - Outlier clamp + rolling stability variance detector            |
|  - Disconnection watchdog (DOUT stuck > 1500 ms -> fault)         |
|  - MC-31 reed switch 40 ms software debounce                      |
|  - Publishes immutable SensorSnapshot under short Spinlock/Mutex  |
+-------------------------------------------------------------------+
                               |
                               v (Read-only thread-safe snapshot)
+-------------------------------------------------------------------+
| Core 1: Arduino loopTask (Networking, FSM, Display, Storage)      |
|  - WiFiManager non-blocking STA/AP state machine & mDNS           |
|  - WebServer HTTP handler + WebSocket hub                         |
|  - DrawerWorkflowFSM (Open -> Light -> Capture -> Close -> Settle)|
|  - LightingController (PWM ramp + auto-off timer)                 |
|  - DisplayController (250 ms dirty-region 16-line SPI updates)    |
|  - InventoryManager + EventLogger (atomic LittleFS persistence)   |
|  - Diagnostics & Watchdog feed (esp_task_wdt)                     |
+-------------------------------------------------------------------+
```

### Non-Blocking Guarantees
- HTTP routes **only read** the latest `SensorSnapshot` and **enqueue** action requests (tare, calibrate, capture, LED override) rather than stalling on hardware I/O.
- Incoming JPEG uploads from ESP32-CAM are **streamed in small chunks (1–2 KB)** directly into a LittleFS `.tmp` file instead of buffering 60–100 KB in internal DRAM.
- TFT rendering uses a **16-line RGB565 strip buffer (`320 × 16 × 2 = 10,240 bytes`)** rather than a 110 KB full framebuffer.

---

## 3. Hardware Abstraction & Simulation Separation

All hardware-facing code implements pure C++ interfaces under `firmware/main_controller/src/hal/`:

| Interface | Real Implementation | Simulation Implementation |
|---|---|---|
| `ILoadCell` | `Hx711LoadCell` | `SimLoadCell` |
| `IDrawerSensor` | `ReedDrawerSensor` | `SimDrawerSensor` |
| `ILighting` | `MosfetLighting` | `SimLighting` |
| `IDisplay` | `St7789Display` | `NullDisplay` / Console log |
| `IClock` | `EspClock` | `FakeClock` (deterministic unit tests) |

### Simulation Integrity Rule
- Simulation mode is controlled by explicit build/runtime configuration and exposed via `system.simulation_mode: true`.
- Every simulated telemetry response includes `"source": "simulated"`.
- The TFT header displays `[SIM]` and the web dashboard pins a high-visibility **SIMULATION MODE** banner so simulated values can never be mistaken for physical sensor measurements.

---

## 4. Multi-Drawer & Shared-Bus Extensibility

While the initial physical system has **one drawer** (`drawer-1`):

1. **Logical Extensibility**: Every API endpoint (`/api/drawers/{id}`, `/api/drawers/{id}/tare`), storage record (`drawers.json`, `items.json`, `events.jsonl`), and camera upload header (`X-Drawer-ID`) is keyed by `drawer_id`.
2. **Reserved Bus Pins (I2C & CAN/TWAI)**:
   - Current BOM peripherals (`ST7789`, `HX711`, `MC-31`, `IRLZ44Z`) do **not** speak I2C or CAN natively and therefore run on their native interfaces (`SPI`, 2-wire `DOUT/SCK`, `GPIO/PWM`).
   - `GPIO 21` (`I2C SDA`) and `GPIO 22` (`I2C SCL`) are intentionally left unassigned so future multi-drawer I2C expanders (`MCP23017` reed matrix, `PCA9685` LED PWM, `NAU7802`+`TCA9548A` load cells, `INA219` power monitor) drop in without reassigning existing pins.
   - `GPIO 16` and `GPIO 17` are also left free on standard ESP32-WROOM-32 boards for optional future UART or ESP32 **TWAI (CAN 2.0B)** transceiver (`SN65HVD230`) communication to remote smart-drawer nodes.

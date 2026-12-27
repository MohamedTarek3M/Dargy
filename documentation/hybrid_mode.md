# Dargy Hybrid Mode (Standalone ESP32 + Laptop Hub)

Dargy supports **both** operating modes simultaneously with zero firmware forks:

1. **Standalone Edge Mode (PC Off)**:
   - The **Main ESP32** continues reading the HX711 load cell and MC-31 reed switch, controlling the MOSFET LED banks and ST7789 TFT display, storing bounded JSON records/snapshots in LittleFS, and hosting the dashboard directly over `http://dargy.local` or `http://192.168.4.1`.
2. **Hybrid Laptop Hub Mode (PC On)**:
   - Run `services/laptop_hub/server.py` on your laptop to get:
     - **SQLite persistence** (`data/hub/dargy.db`, WAL mode) with extended weight sample history (`20,000` samples), events, and JPEG capture archive on disk.
     - **Live MJPEG video preview** (`/api/camera/stream`) proxied directly from the ESP32-CAM (`http://<cam-ip>/stream` at ~10 FPS ceiling) or generated live in simulation mode.
     - **Local OpenCV + pHash/HSV computer vision** (`services/laptop_hub/vision.py`) providing contour object counting, annotated overlays (`/api/camera/annotated.jpg`), and reference-photo matching.
     - **CSV exports** for inventory (`/api/inventory/export.csv`) and activity history (`/api/events/export.csv`).
     - **Live frontend edits** — serves `dashboard/src/` directly without rebuilding `.gz` assets.

---

## Launch Commands

### Double-Click Launcher (Windows)
Run [run_dargy.bat](file:///c:/Users/Mohamed%20Tarek/Documents/GitHub/Smart-Storage-and-Inventory-Management-System-Project/run_dargy.bat) from the project root to pick **Simulation** or **ESP32 bridge** mode and automatically open `http://127.0.0.1:8090` in your browser. You can also pass arguments directly:
```bat
run_dargy.bat sim
run_dargy.bat esp32 http://192.168.4.1
```

### Simulation Mode (No Hardware Attached)
```powershell
powershell -ExecutionPolicy Bypass -File scripts/start_laptop_hub.ps1 -Mode sim
```
Open `http://127.0.0.1:8090`. All readings and streams are explicitly labeled as simulated.

### Live ESP32 Bridge Mode (Connected to Hardware)
Connect your laptop to the same Wi-Fi network as Dargy (or directly to `Dargy-AP`), then run:
```powershell
powershell -ExecutionPolicy Bypass -File scripts/start_laptop_hub.ps1 -Mode esp32 -Esp32Url http://192.168.4.1
```
Optional: pass `-CamUrl http://<esp32-cam-ip>` if you want to pin the camera MJPEG source explicitly.

---

## ESP32-CAM Streaming Endpoints

Added in `firmware/camera_controller/camera_controller.ino`:

| Endpoint | Response | Purpose |
|---|---|---|
| `GET /health` | JSON | Camera readiness, free heap, free PSRAM, last error |
| `GET /jpg` | `image/jpeg` | Single live frame for Laptop Hub preview |
| `GET /stream` | `multipart/x-mixed-replace` | Live MJPEG stream (~10 FPS cap) for Laptop Hub proxy |
| `POST /capture` | JSON | Trigger capture + upload to Main ESP32 |

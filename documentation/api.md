# Dargy REST API & WebSocket Specification

All endpoints are served directly by the **Main ESP32** on port `80` (HTTP REST) and WebSocket (`ws://<host>:81/ws` or `/ws`, dynamically published in `/api/dashboard` so the frontend connects seamlessly in both AP and STA modes).

---

## 1. Security & Validation Rules

1. **Sensitive Data Protection**: `GET /api/settings` **never** returns `sta_pass`, `ap_pass`, `cam_token`, or `admin_pin_hash`. Write-only password fields return `"configured": true | false`.
2. **Dashboard Action Protection**: Mutating endpoints (`POST`, `PUT`, `DELETE`) verify the configured PIN/session header `Authorization: Bearer <token>` (or `X-Dargy-Token`) when authentication is enabled.
3. **Camera Device Authentication**: `POST /api/devices/register`, `POST /api/devices/telemetry`, and `POST /api/camera/upload` require `X-Device-ID` and `X-Device-Token` matching provisioned NVS device credentials.
4. **Strict Payload Bounds**: Requests exceeding JSON buffer limits (`> 8 KB`) or image upload limit (`> 120 KB`) are rejected cleanly with `413 Payload Too Large`. Invalid JPEGs (missing `0xFF 0xD8` SOI or `0xFF 0xD9` EOI) return `400 Bad Request`.

---

## 2. Standard Error Response

```json
{
  "ok": false,
  "error": {
    "code": "VALIDATION_ERROR",
    "message": "calibration_weight_g must be greater than 0"
  }
}
```

---

## 3. Endpoints

### 3.1 System & Dashboard
| Method | Path | Description |
|---|---|---|
| `GET` | `/api/health` | Liveness, uptime, free heap, LittleFS usage, simulation flag, power flag (`monitoring_available: false`) |
| `GET` | `/api/dashboard` | Consolidated overview snapshot (counts, weight, drawer state, ESP32/CAM health, last activity, WS port) |
| `GET` | `/api/diagnostics` | Heap min watermark, LittleFS bytes free/used, Wi-Fi RSSI, watchdog resets, task stats |

### 3.2 Drawers & Sensors
| Method | Path | Description |
|---|---|---|
| `GET` | `/api/drawers` | List drawers (Phase 1: `["drawer-1"]`) |
| `GET` | `/api/drawers/{id}` | Full drawer details (net/gross/tare weight, raw HX711, reed state, LED PWM, last capture) |
| `GET` | `/api/drawers/{id}/weight` | Recent weight history ring buffer (`samples[]`) + current stability status |
| `GET` | `/api/drawers/{id}/status` | Lightweight live status telemetry |
| `POST` | `/api/drawers/{id}/tare` | Zero current scale offset (requires stable/connected load cell unless forced) |
| `POST` | `/api/drawers/{id}/calibrate` | Known-weight calibration: `{"known_weight_g": 500.0}` |
| `POST` | `/api/drawers/{id}/lighting` | Manual LED control: `{"on": true, "brightness": 80}` (`0–100`) |
| `POST` | `/api/drawers/{id}/refresh` | Trigger non-blocking immediate sensor snapshot/display refresh |

### 3.3 Inventory Management
| Method | Path | Description |
|---|---|---|
| `GET` | `/api/inventory` | List all registered items (filterable by `drawer_id`, `category`, `search`) |
| `POST` | `/api/inventory` | Create item (`name`, `category`, `unit_weight_g`, `quantity`, `drawer_id`, `min_threshold`, `description`) |
| `PUT` | `/api/inventory/{id}` | Update item fields or record manual user quantity correction (`source: "user_verified"`) |
| `DELETE` | `/api/inventory/{id}` | Delete item and clean up orphan reference image |
| `POST` | `/api/inventory/{id}/reference` | Upload compact JPEG reference thumbnail (`<= 25 KB`, `image/jpeg`) |
| `GET` | `/api/inventory/{id}/reference` | Serve item reference JPEG thumbnail |
| `POST` | `/api/inventory/{id}/verify` | Confirm or override uncertain quantity/classification (`user_verified = true`) |

### 3.4 Camera & Recognition
| Method | Path | Description |
|---|---|---|
| `POST` | `/api/devices/register` | ESP32-CAM registration (`device_id`, `firmware_version`, `ip`, `camera_model`) |
| `POST` | `/api/devices/telemetry` | ESP32-CAM heartbeat; response includes `{ "capture_requested": bool, "request_id": "..." }` |
| `GET` | `/api/camera/status` | Camera online/offline status, last heartbeat age, last capture metadata, external CV status |
| `POST` | `/api/camera/capture` | Request manual capture from dashboard |
| `POST` | `/api/camera/upload` | `multipart/form-data` JPEG upload from ESP32-CAM (file field `image`; `X-Device-ID`, `X-Device-Token`, `X-Request-ID`, `X-Drawer-ID`, `X-Trigger`) |
| `GET` | `/api/camera/latest.jpg` | Serve latest captured JPEG from LittleFS |
| `GET` | `/api/camera/captures/{id}.jpg` | Serve retained capture by ID |
| `GET` | `/api/recognition/history` | List recent recognition records (`confidence`, `status`, `external_cv_available`) |
| `POST` | `/api/recognition/{id}/verify` | User confirms/corrects recognition result (`item_id`, `category`, `quantity`) |

### 3.5 Events, Settings, Backup & Simulation
| Method | Path | Description |
|---|---|---|
| `GET` | `/api/events` | Paginated/filtered activity history (`?type=...&from=...&to=...`) |
| `GET` | `/api/settings` | Non-secret settings & Wi-Fi status (passwords omitted) |
| `PUT` | `/api/settings` | Update filter settings, LED timeout, capture mode, Wi-Fi mode/SSID/pass, optional external CV URL |
| `GET` | `/api/backup` | Export JSON backup bundle |
| `POST` | `/api/restore` | Validate and restore JSON backup bundle |
| `POST` | `/api/sim/state` | *(Available ONLY when built/enabled with Simulation Mode)* Inject simulated weight, reed open/close, or disconnect fault for testing |

---

## 4. WebSocket Real-Time Protocol (`/ws`)

Upon connection, the Main ESP32 emits an initial `"snapshot"` event and subsequently broadcasts incremental events:

```json
{
  "event": "telemetry",
  "ts": 1700000105,
  "source": "hardware",
  "drawer_id": "drawer-1",
  "weight_g": 42.3,
  "raw": 241890,
  "stable": true,
  "sensor_connected": true,
  "drawer_open": false,
  "led_on": false,
  "led_brightness": 0,
  "camera_online": true
}
```

Other pushed event types: `"drawer_event"`, `"capture_ready"`, `"inventory_updated"`, `"recognition_updated"`, `"alert"`.
If WebSocket disconnects or is blocked by a client browser, the frontend automatically falls back to polling `GET /api/dashboard` every 2 seconds.

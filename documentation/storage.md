# Persistent Storage & Data Schemas

Dargy avoids heavy PC-oriented databases (such as SQLite) and uses the native ESP32 storage hierarchy: **NVS (`Preferences`)** for small atomic configuration/calibration keys and **LittleFS** for structured JSON/JSONL records, gzipped UI assets, and bounded image storage.

---

## 1. Storage Split (NVS vs. LittleFS)

### 1.1 NVS (`Preferences` namespaces)
Wear-leveled key-value flash storage ideal for small critical settings that must survive LittleFS formatting or power loss:

- `sb_net`: `mode` (`"sta" | "ap" | "ap_sta"`), `sta_ssid`, `sta_pass`, `ap_ssid`, `ap_pass`, `mdns_host` (`"dargy"`).
- `sb_auth`: `admin_pin_hash`, `cam_device_id`, `cam_token`, `session_secret`.
- `sb_cal`: `drawer1_factor` (`float`), `drawer1_tare` (`int32` raw offset), `drawer1_cal_ts` (`uint64`), `drawer1_cal_valid` (`bool`).

### 1.2 LittleFS File Layout
```text
/www/
  index.html.gz
  app.css.gz
  app.js.gz
/config/
  settings.json             # Sensor filters, lighting timeout, camera behavior, external CV URL
/data/
  drawers.json              # Drawer registry (multi-drawer array; drawer-1 initial)
  items.json                # Registered item catalog & unit weights
  events.jsonl              # Bounded append-style log (max 200 entries; auto-trimmed)
  recognition.json          # Bounded recognition history (last 20 detections)
/images/
  captures/
    cap_latest.jpg          # Latest capture (or circular slots cap_0.jpg..cap_4.jpg)
    captures_index.json     # Metadata ring buffer (max 5 captures)
  refs/
    ref_<item_id>.jpg       # User-uploaded reference thumbnails (capped quota)
```

---

## 2. Flash Wear & Power-Loss Protection

1. **Atomic Write Pattern**: Every JSON state file (`items.json`, `drawers.json`, `settings.json`, `captures_index.json`, `recognition.json`) is written via:
   1. Serialize to `<path>.tmp`.
   2. Flush and verify byte count > 0 and valid JSON framing.
   3. `LittleFS.rename("<path>.tmp", "<path>")` (replacing target atomically).
   4. On boot, clean up orphaned `.tmp` files; if primary file fails validation, initialize cleanly and log a storage-recovery diagnostic event.
2. **Zero Continuous Sample Writes**: Load-cell samples (`10 Hz`) live **only in a RAM ring buffer** (last 120 samples). Flash writes happen **only** on state transitions (drawer settled with inventory delta, user edits, calibration, or settings updates).
3. **Bounded Flash Quotas**:
   - **Capture JPEGs**: Maximum **5 latest images** (`<= 100 KB` each, typically `35–60 KB`), oldest deleted automatically before accepting a new capture.
   - **Reference Images**: Capped at **25 KB** per thumbnail and total `/images/refs` quota check so reference uploads can never starve `/data/` JSON writes.
   - **Event Log**: Capped at **200 entries** (trimming oldest 50 when exceeded).

---

## 3. Data Record Schemas

### 3.1 Drawer Record (`/data/drawers.json`)
```json
{
  "schema_version": 1,
  "drawers": [
    {
      "id": "drawer-1",
      "name": "Main Storage Drawer",
      "active_item_id": "item-001",
      "tare_offset": 12450,
      "calibration_factor": 420.5,
      "empty_weight_g": 0.0,
      "lighting_auto": true,
      "lighting_timeout_s": 120,
      "last_capture_id": "cap-1700000100",
      "last_activity_ts": 1700000105,
      "updated_at": 1700000105
    }
  ]
}
```

### 3.2 Item Record (`/data/items.json`)
```json
{
  "schema_version": 1,
  "items": [
    {
      "id": "item-001",
      "drawer_id": "drawer-1",
      "name": "10k Ohm Resistors (0.25W)",
      "category": "Electronics",
      "description": "Carbon film axial resistors",
      "quantity": 25,
      "unit_weight_g": 0.24,
      "measured_weight_g": 6.0,
      "min_threshold": 10,
      "ref_image": "/images/refs/ref_item-001.jpg",
      "confidence": 0.94,
      "source": "user_verified",
      "needs_verification": false,
      "updated_at": 1700000105
    }
  ]
}
```
Supported categories: `"Electronics"`, `"Stationery"`, `"Tools"`, `"Miscellaneous"`, `"Unknown"`.
Supported sources: `"user_verified"`, `"weight_estimated"`, `"vision_assisted"`, `"simulated"`.

### 3.3 Event Record (`/data/events.jsonl` — one JSON object per line)
```json
{
  "id": "evt-0042",
  "ts": 1700000105,
  "drawer_id": "drawer-1",
  "type": "quantity_increased",
  "source": "hardware",
  "detail": "Net weight +2.40g -> estimated +10 units (confidence 0.92)",
  "item_id": "item-001",
  "delta_g": 2.40,
  "delta_qty": 10
}
```

### 3.4 Capture & Recognition Record (`/data/captures_index.json` & `recognition.json`)
```json
{
  "id": "cap-1700000100",
  "drawer_id": "drawer-1",
  "path": "/images/captures/cap_0.jpg",
  "size_bytes": 42180,
  "trigger": "drawer_open_settled",
  "ts": 1700000100,
  "recognition": {
    "status": "needs_verification",
    "predicted_category": "Electronics",
    "predicted_item_id": null,
    "confidence": 0.42,
    "engine": "local_descriptor",
    "external_cv_available": false,
    "verified_by_user": false
  }
}
```

---

## 4. Backup and Restore Format

`GET /api/backup` streams a single JSON bundle containing:
- `schema_version`
- `exported_at`
- `settings` (excluding Wi-Fi passwords, API secrets, and auth hashes)
- `calibration` (non-secret scale factors & tare offsets)
- `drawers`
- `items`
- `events` (recent history)

`POST /api/restore` validates schema version, item/drawer field bounds, and restores atomically without wiping Wi-Fi connectivity or credentials.

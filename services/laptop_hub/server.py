"""Dargy Hybrid Laptop Hub Server.

Runs alongside the standalone ESP32 firmware:
  - In `sim` mode: SQLite persistence + live OpenCV vision + simulated MJPEG video stream.
  - In `esp32` mode: Polls & bridges the real Main ESP32 + proxies live ESP32-CAM MJPEG
    stream (`/stream`) while persisting full history/snapshots in SQLite and running
    local OpenCV contour & pHash+HSV matching on the laptop.

The Main ESP32 remains fully functional standalone when this hub is stopped.

Usage:
    python -m services.laptop_hub.server --mode sim --port 8090 --ws-port 8091
    python -m services.laptop_hub.server --mode esp32 --esp32-url http://192.168.4.1
"""

from __future__ import annotations

import argparse
import base64
import csv
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import math
from pathlib import Path
import random
import socket
import struct
import sys
import threading
import time
from typing import Any, Dict, List, Optional, Tuple
from urllib.parse import parse_qs, urlparse
import urllib.request

ROOT = Path(__file__).resolve().parent.parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
if str(ROOT / "scripts") not in sys.path:
    sys.path.insert(0, str(ROOT / "scripts"))

from demo_dashboard_server import render_simulated_drawer_jpeg  # noqa: E402
from services.laptop_hub.db import HubDatabase  # noqa: E402
from services.laptop_hub import vision  # noqa: E402

DASHBOARD_SRC = ROOT / "dashboard" / "src"
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def default_settings(mode: str) -> Dict[str, Any]:
    return {
        "device_name": "Dargy-Hybrid",
        "network": {
            "mode": "ap_sta",
            "sta_ssid": "Workshop-WiFi" if mode == "sim" else "",
            "sta_password_configured": mode == "sim",
            "ap_ssid": "Dargy-AP",
            "ap_password_configured": False,
            "mdns_host": "dargy",
        },
        "auth": {
            "dashboard_auth_enabled": False,
            "pin_configured": False,
            "cam_device_id": "dargy-cam-1",
            "cam_token_configured": True,
        },
        "calibration": {
            "calibrated": mode == "sim",
            "calibration_factor": 420.5,
            "tare_offset": 14820,
            "calibration_ts": int(time.time()) if mode == "sim" else 0,
        },
        "sensor": {
            "ema_alpha": 0.3,
            "stability_band_g": 0.5,
            "stability_samples": 8,
            "deadband_g": 0.4,
            "reed_open_high": True,
            "simulation_mode": mode == "sim",
        },
        "lighting": {
            "auto_on_open": True,
            "default_brightness": 85,
            "timeout_s": 120,
        },
        "camera": {
            "capture_on_open": True,
            "capture_on_close": True,
            "settle_delay_ms": 450,
            "jpeg_quality": 14,
            "frame_size": "VGA",
            "external_cv_enabled": True,
            "external_cv_url": "local://opencv-hub",
        },
    }


class LaptopHubApp:
    """Hybrid backend uniting SQLite, OpenCV vision, simulation, and real ESP32 bridge."""

    def __init__(
        self,
        db: HubDatabase,
        mode: str = "sim",
        ws_port: int = 8091,
        esp32_url: str = "",
        cam_url: str = "",
    ):
        self.db = db
        self.mode = mode  # "sim" or "esp32"
        self.ws_port = ws_port
        self.esp32_url = esp32_url.rstrip("/")
        self.cam_url = cam_url.rstrip("/")
        self.start_ts = time.time()
        self.lock = threading.RLock()
        self.http_requests = 0
        self.ws_clients = 0

        self.db.seed_defaults_if_empty(default_settings(mode), seed_demo_items=(mode == "sim"))

        # Live runtime sensor state
        self.esp32_online = (mode == "sim")
        self.esp32_ip = "127.0.0.1 (Hub Sim)" if mode == "sim" else self.esp32_url
        self.esp32_rssi = -50 if mode == "sim" else 0
        self.esp32_free_heap = 182400 if mode == "sim" else 0
        self.cam_online = (mode == "sim")
        self.cam_ip = "127.0.0.1" if mode == "sim" else ""
        self.cam_rssi = -52 if mode == "sim" else 0
        self.cam_free_psram = 3890000 if mode == "sim" else 0
        self.cam_last_error = ""
        self.last_seen_esp32_cap_id = ""

        self.target_weight_g = 120.0 if mode == "sim" else 0.0
        self.current_weight_g = 120.0 if mode == "sim" else 0.0
        self.raw_reading = self._grams_to_raw(self.current_weight_g)
        self.stable = True
        self.drawer_open = False
        self.sensor_connected = (mode == "sim")
        self.led_on = False
        self.led_brightness = 0
        self.last_cv_note = ""

        # Seed initial history & snapshot in sim mode if DB is empty
        if mode == "sim":
            if not self.db.get_recent_samples(1):
                now_ms = int(time.time() * 1000)
                for i in range(30):
                    t = now_ms - (30 - i) * 500
                    w = 100.0 if i < 12 else (112.0 if i < 15 else 120.0 + math.sin(i * 0.5) * 0.05)
                    self.db.append_sample(t, self._grams_to_raw(w), w, i >= 18, "simulated")
            if not self.db.get_latest_capture():
                self._capture_and_analyze("hub_startup")
                # Seed reference photo for item-0001 so CV matching works out-of-the-box in sim
                latest = self.db.get_latest_capture()
                if latest and self.db.get_item("item-0001") and not self.db.get_ref_image_bytes("item-0001"):
                    jpg = Path(latest["path"]).read_bytes()
                    self.db.store_ref_image("item-0001", jpg)

    def _grams_to_raw(self, grams: float) -> int:
        s = self.db.get_settings()
        cal = s.get("calibration", {}).get("calibration_factor", 420.5)
        tare = s.get("calibration", {}).get("tare_offset", 14820)
        return int(round(tare + grams * cal))

    def _http_esp32(self, method: str, path: str, payload: Optional[Dict[str, Any]] = None, timeout: float = 3.0) -> Tuple[int, bytes]:
        url = self.esp32_url + path
        data = json.dumps(payload).encode("utf-8") if payload is not None else None
        headers = {"Content-Type": "application/json"} if data is not None else {}
        req = urllib.request.Request(url, data=data, headers=headers, method=method)
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read()

    def poll_esp32_once(self) -> None:
        if self.mode != "esp32" or not self.esp32_url:
            return
        try:
            _, raw_dash = self._http_esp32("GET", "/api/dashboard", timeout=2.5)
            dash = json.loads(raw_dash.decode("utf-8"))
            _, raw_dr = self._http_esp32("GET", "/api/drawers/drawer-1", timeout=2.5)
            dr = json.loads(raw_dr.decode("utf-8"))
            _, raw_cam = self._http_esp32("GET", "/api/camera/status", timeout=2.5)
            cam = json.loads(raw_cam.decode("utf-8"))

            with self.lock:
                self.esp32_online = True
                self.esp32_ip = dash["system"].get("ip", self.esp32_url)
                self.esp32_rssi = int(dash["system"].get("rssi", 0))
                self.esp32_free_heap = int(dash["system"].get("free_heap", 0))
                self.current_weight_g = float(dr.get("measured_weight_g", 0.0))
                self.raw_reading = int(dr.get("raw_reading", 0))
                self.stable = bool(dr.get("stable", False))
                self.drawer_open = bool(dr.get("open", False))
                self.sensor_connected = bool(dr.get("sensor_connected", False))
                self.led_on = bool(dr.get("led_on", False))
                self.led_brightness = int(dr.get("led_brightness", 0))
                self.cam_online = bool(cam.get("online", False))
                self.cam_ip = cam.get("ip", "")
                self.cam_rssi = int(cam.get("rssi", 0))
                self.cam_free_psram = int(cam.get("free_psram", 0))
                self.cam_last_error = cam.get("last_error", "")
                self.db.append_sample(int(time.time() * 1000), self.raw_reading, self.current_weight_g, self.stable, "hardware")

            # Mirror newly captured image from ESP32 into Laptop SQLite + run CV
            latest_id = cam.get("latest_capture_id", "")
            if latest_id and latest_id != self.last_seen_esp32_cap_id:
                self.last_seen_esp32_cap_id = latest_id
                try:
                    _, jpg = self._http_esp32("GET", "/api/camera/latest.jpg", timeout=4.0)
                    self._store_and_analyze_jpeg(jpg, "esp32_mirror")
                except Exception:
                    pass
        except Exception:
            with self.lock:
                self.esp32_online = False

    def tick(self) -> None:
        if self.mode == "esp32":
            self.poll_esp32_once()
            return
        with self.lock:
            if not self.sensor_connected:
                return
            jitter = random.uniform(-0.04, 0.04)
            self.current_weight_g = round(self.current_weight_g + (self.target_weight_g - self.current_weight_g) * 0.65 + jitter, 2)
            self.raw_reading = self._grams_to_raw(self.current_weight_g)
            self.stable = abs(self.target_weight_g - self.current_weight_g) <= 0.2
            self.db.append_sample(int(time.time() * 1000), self.raw_reading, self.current_weight_g, self.stable, "simulated")

    def active_cam_stream_base(self) -> str:
        if self.cam_url:
            return self.cam_url
        if self.cam_ip and self.mode == "esp32":
            return f"http://{self.cam_ip}"
        return ""

    def render_live_frame_jpeg(self) -> bytes:
        """Return one live JPEG frame (proxied from ESP32-CAM or simulated)."""
        base = self.active_cam_stream_base()
        if self.mode == "esp32" and base:
            with urllib.request.urlopen(base + "/jpg", timeout=2.5) as resp:
                return resp.read()
        with self.lock:
            drawer = self.db.get_drawer("drawer-1") or {}
            active = self.db.get_item(drawer.get("active_item_id") or "")
            name = active["name"] if active else "Unassigned Drawer"
            qty = active["quantity"] if active else 0
            return render_simulated_drawer_jpeg(
                self.drawer_open,
                self.led_on if self.drawer_open or self.led_on else True,
                self.led_brightness if self.led_on else 75,
                name,
                qty,
                self.current_weight_g,
                "LIVE-HUB",
            )

    def _store_and_analyze_jpeg(self, jpeg_bytes: bytes, trigger: str) -> Dict[str, Any]:
        cap_id = self.db.next_capture_id()
        refs = self.db.list_reference_files()
        analysis = vision.analyze_capture(jpeg_bytes, refs)
        ts_s = int(time.time())
        cap = self.db.store_capture(
            cap_id,
            jpeg_bytes,
            trigger,
            ts=ts_s,
            annotated_jpeg=analysis["annotated_jpeg"],
            object_count_est=analysis["object_count_est"],
        )
        rec = {
            "id": f"rec-{cap_id}",
            "capture_id": cap_id,
            "drawer_id": "drawer-1",
            "status": analysis["status"],
            "predicted_category": analysis["predicted_category"],
            "predicted_item_id": analysis["predicted_item_id"],
            "confidence": analysis["confidence"],
            "engine": analysis["engine"],
            "external_cv_available": True,
            "verified_by_user": False,
            "note": analysis["note"],
            "object_count_est": analysis["object_count_est"],
            "ts": ts_s,
        }
        self.db.add_recognition(rec)
        self.last_cv_note = analysis["note"]
        self.db.append_event(
            "camera_captured",
            "camera",
            f"Captured {cap_id} ({len(jpeg_bytes)} B) — {analysis['note']}",
        )
        return {"capture": cap, "recognition": rec}

    def _capture_and_analyze(self, trigger: str) -> Dict[str, Any]:
        if self.mode == "esp32":
            base = self.active_cam_stream_base()
            if base:
                try:
                    with urllib.request.urlopen(base + "/jpg", timeout=4.0) as resp:
                        return self._store_and_analyze_jpeg(resp.read(), trigger)
                except Exception:
                    pass
            if self.esp32_url:
                try:
                    self._http_esp32("POST", "/api/camera/capture", {"drawer_id": "drawer-1"}, timeout=3.0)
                except Exception:
                    pass
            raise RuntimeError("ESP32-CAM snapshot unreachable")

        with self.lock:
            drawer = self.db.get_drawer("drawer-1") or {}
            active = self.db.get_item(drawer.get("active_item_id") or "")
            name = active["name"] if active else "Unassigned Drawer"
            qty = active["quantity"] if active else 0
            cap_id = self.db.next_capture_id()
            jpg = render_simulated_drawer_jpeg(
                self.drawer_open,
                self.led_on if self.led_on else True,
                self.led_brightness if self.led_on else 85,
                name,
                qty,
                self.current_weight_g,
                cap_id,
            )
            return self._store_and_analyze_jpeg(jpg, trigger)

    def _reconcile_sim_weight(self) -> None:
        drawer = self.db.get_drawer("drawer-1") or {}
        active = self.db.get_item(drawer.get("active_item_id") or "")
        if not active or active["unit_weight_g"] <= 0:
            return
        est_qty = max(0, int(round(max(0.0, self.target_weight_g) / active["unit_weight_g"])))
        prev_qty = active["quantity"]
        delta_g = self.target_weight_g - active["measured_weight_g"]
        deadband = self.db.get_settings().get("sensor", {}).get("deadband_g", 0.4)
        if abs(delta_g) < deadband:
            return
        active["quantity"] = est_qty
        active["measured_weight_g"] = round(self.target_weight_g, 2)
        active["confidence"] = 0.94
        active["source"] = "simulated"
        active["needs_verification"] = False
        active["updated_at"] = int(time.time())
        self.db.upsert_item(active)
        if est_qty != prev_qty:
            self.db.append_event(
                "quantity_increased" if est_qty > prev_qty else "quantity_decreased",
                "simulated",
                f"{active['name']}: qty {prev_qty} -> {est_qty} (delta {delta_g:+.2f}g)",
                active["id"],
                delta_g,
                est_qty - prev_qty,
            )

    def telemetry_ws_payload(self) -> str:
        with self.lock:
            return json.dumps({
                "event": "telemetry",
                "ts": int(time.time() * 1000),
                "source": "simulated" if self.mode == "sim" else "hardware",
                "drawer_id": "drawer-1",
                "weight_g": self.current_weight_g,
                "net_weight_g": self.current_weight_g,
                "raw": self.raw_reading,
                "stable": self.stable,
                "sensor_connected": self.sensor_connected,
                "health": "simulated" if (self.mode == "sim" and self.sensor_connected) else ("ok" if self.sensor_connected else "disconnected"),
                "drawer_open": self.drawer_open,
                "led_on": self.led_on,
                "led_brightness": self.led_brightness,
                "camera_online": self.cam_online,
            })

    def handle_request(self, method: str, raw_path: str, body_bytes: bytes = b"") -> Tuple[int, str, bytes]:
        parsed = urlparse(raw_path)
        path = parsed.path
        qs = parse_qs(parsed.query)

        with self.lock:
            self.http_requests += 1

            # Live frontend served directly from dashboard/src/ (zero rebuild needed!)
            if method == "GET" and path in ("/", "/index.html"):
                return 200, "text/html; charset=utf-8", (DASHBOARD_SRC / "index.html").read_bytes()
            if method == "GET" and path == "/app.css":
                return 200, "text/css; charset=utf-8", (DASHBOARD_SRC / "app.css").read_bytes()
            if method == "GET" and path == "/app.js":
                return 200, "application/javascript; charset=utf-8", (DASHBOARD_SRC / "app.js").read_bytes()

            def ok_json(obj: Any, status: int = 200) -> Tuple[int, str, bytes]:
                return status, "application/json", json.dumps(obj).encode("utf-8")

            def err_json(status: int, code: str, msg: str) -> Tuple[int, str, bytes]:
                return status, "application/json", json.dumps({"ok": False, "error": {"code": code, "message": msg}}).encode("utf-8")

            def body_json() -> Dict[str, Any]:
                return json.loads(body_bytes.decode("utf-8")) if body_bytes else {}

            if method == "GET" and path == "/api/hub/info":
                return ok_json({
                    "ok": True,
                    "hub_mode": True,
                    "storage_engine": "sqlite",
                    "bridge_mode": self.mode,
                    "esp32_url": self.esp32_url,
                    "esp32_online": self.esp32_online,
                    "stream_available": True,
                    "stream_url": "/api/camera/stream",
                    "annotated_url": "/api/camera/annotated.jpg",
                    "cv_available": True,
                    "db_stats": self.db.stats(),
                })

            if method == "POST" and path == "/api/hub/analyze":
                try:
                    res = self._capture_and_analyze("manual_cv_analyze")
                    return ok_json({"ok": True, "recognition": res["recognition"], "capture_id": res["capture"]["id"]})
                except Exception as exc:
                    return err_json(503, "CV_ERROR", str(exc))

            if method == "GET" and path == "/api/events/export.csv":
                buf = io.StringIO()
                w = csv.writer(buf)
                w.writerow(["id", "ts", "drawer_id", "type", "source", "detail", "item_id", "delta_g", "delta_qty"])
                for e in self.db.list_events(limit=5000):
                    w.writerow([e["id"], e["ts"], e["drawer_id"], e["type"], e["source"], e["detail"], e["item_id"] or "", e["delta_g"], e["delta_qty"]])
                return 200, "text/csv; charset=utf-8", buf.getvalue().encode("utf-8")

            if method == "GET" and path == "/api/inventory/export.csv":
                buf = io.StringIO()
                w = csv.writer(buf)
                w.writerow(["id", "drawer_id", "name", "category", "quantity", "unit_weight_g", "measured_weight_g", "min_threshold", "confidence", "source", "needs_verification"])
                for i in self.db.list_items():
                    w.writerow([i["id"], i["drawer_id"], i["name"], i["category"], i["quantity"], i["unit_weight_g"], i["measured_weight_g"], i["min_threshold"], i["confidence"], i["source"], i["needs_verification"]])
                return 200, "text/csv; charset=utf-8", buf.getvalue().encode("utf-8")

            if method == "GET" and path == "/api/health":
                settings = self.db.get_settings()
                return ok_json({
                    "ok": True,
                    "hub_mode": True,
                    "device_name": settings.get("device_name", "Dargy-Hybrid"),
                    "firmware_version": "0.3.0-hub",
                    "uptime_ms": int((time.time() - self.start_ts) * 1000),
                    "free_heap": self.esp32_free_heap,
                    "storage_healthy": True,
                    "simulation_mode": self.mode == "sim",
                    "power": {"monitoring_available": False, "battery_percent": None, "voltage_v": None},
                })

            if method == "GET" and path == "/api/dashboard":
                settings = self.db.get_settings()
                items = self.db.list_items()
                drawer = self.db.get_drawer("drawer-1") or {}
                latest = self.db.get_latest_capture()
                return ok_json({
                    "ok": True,
                    "hub_mode": True,
                    "storage_engine": "sqlite",
                    "stream_available": self.mode == "sim" or bool(self.active_cam_stream_base()),
                    "cv_available": True,
                    "ts": int(time.time()),
                    "ws_port": self.ws_port,
                    "simulation_mode": self.mode == "sim",
                    "source": "simulated" if self.mode == "sim" else "hardware",
                    "summary": {
                        "registered_item_types": len(items),
                        "total_estimated_quantity": sum(i["quantity"] for i in items),
                        "measured_weight_g": self.current_weight_g,
                        "net_weight_g": self.current_weight_g,
                        "needs_verification_count": sum(1 for i in items if i["needs_verification"]),
                    },
                    "system": {
                        "esp32_online": self.esp32_online,
                        "wifi_mode": settings.get("network", {}).get("mode", "ap_sta"),
                        "sta_connected": self.esp32_online,
                        "ap_active": self.mode == "sim",
                        "ip": self.esp32_ip,
                        "mdns": "dargy.local",
                        "rssi": self.esp32_rssi,
                        "free_heap": self.esp32_free_heap,
                        "storage_healthy": True,
                        "battery_monitoring_available": False,
                    },
                    "camera": {
                        "online": self.cam_online,
                        "registered": self.cam_online,
                        "device_id": "dargy-cam-1",
                        "last_error": self.cam_last_error,
                        "latest_image_url": "/api/camera/latest.jpg" if latest else "",
                        "last_capture_ts": latest["ts"] if latest else 0,
                        "external_cv_enabled": True,
                        "external_cv_available": True,
                    },
                    "drawer": {
                        "id": "drawer-1",
                        "name": drawer.get("name", "Main Storage Drawer"),
                        "open": self.drawer_open,
                        "stable": self.stable,
                        "sensor_connected": self.sensor_connected,
                        "sensor_health": "simulated" if (self.mode == "sim" and self.sensor_connected) else ("ok" if self.sensor_connected else "disconnected"),
                        "led_on": self.led_on,
                        "led_brightness": self.led_brightness,
                        "active_item_id": drawer.get("active_item_id") or "",
                        "last_activity_ts": drawer.get("last_activity_ts", 0),
                    },
                    "recent_events": self.db.list_events(limit=5),
                })

            if method == "GET" and path == "/api/diagnostics":
                st = self.db.stats()
                return ok_json({
                    "ok": True,
                    "hub_mode": True,
                    "storage_engine": "sqlite",
                    "uptime_ms": int((time.time() - self.start_ts) * 1000),
                    "free_heap": self.esp32_free_heap,
                    "min_free_heap": max(0, self.esp32_free_heap - 18000),
                    "max_alloc_heap": 110592,
                    "littlefs_total_bytes": 100 * 1024 * 1024,
                    "littlefs_used_bytes": st["db_bytes"],
                    "storage_healthy": True,
                    "corruption_recovered": False,
                    "wifi_mode": self.db.get_settings().get("network", {}).get("mode", "ap_sta"),
                    "sta_connected": self.esp32_online,
                    "ap_active": self.mode == "sim",
                    "ip": self.esp32_ip,
                    "wifi_rssi": self.esp32_rssi,
                    "ws_clients": self.ws_clients,
                    "http_requests": self.http_requests,
                    "reset_reason": f"hub_{self.mode}",
                    "last_error_code": 0,
                    "last_error_msg": "",
                    "db_stats": st,
                })

            if method == "GET" and path == "/api/drawers/drawer-1":
                drawer = self.db.get_drawer("drawer-1") or {}
                active = self.db.get_item(drawer.get("active_item_id") or "")
                latest = self.db.get_latest_capture()
                return ok_json({
                    "ok": True,
                    "id": "drawer-1",
                    "name": drawer.get("name", "Main Storage Drawer"),
                    "source": "simulated" if self.mode == "sim" else "hardware",
                    "measured_weight_g": self.current_weight_g,
                    "empty_container_g": drawer.get("empty_container_g", 0.0),
                    "net_weight_g": self.current_weight_g,
                    "raw_reading": self.raw_reading,
                    "filtered_raw": self.raw_reading,
                    "calibrated": bool(self.db.get_settings().get("calibration", {}).get("calibrated", False)),
                    "stable": self.stable,
                    "sensor_connected": self.sensor_connected,
                    "sensor_health": "simulated" if (self.mode == "sim" and self.sensor_connected) else ("ok" if self.sensor_connected else "disconnected"),
                    "open": self.drawer_open,
                    "led_on": self.led_on,
                    "led_brightness": self.led_brightness,
                    "last_sensor_update_ms": int((time.time() - self.start_ts) * 1000),
                    "last_capture_id": latest["id"] if latest else "",
                    "last_capture_ts": latest["ts"] if latest else 0,
                    "active_item_id": drawer.get("active_item_id") or "",
                    "estimated_item_count": active["quantity"] if active else 0,
                })

            if method == "GET" and path == "/api/drawers/drawer-1/weight":
                return ok_json({
                    "ok": True,
                    "drawer_id": "drawer-1",
                    "source": "simulated" if self.mode == "sim" else "hardware",
                    "weight_g": self.current_weight_g,
                    "raw": self.raw_reading,
                    "stable": self.stable,
                    "sensor_connected": self.sensor_connected,
                    "samples": self.db.get_recent_samples(limit=120),
                })

            if method == "POST" and path == "/api/drawers/drawer-1/tare":
                if self.mode == "esp32":
                    try:
                        st, raw = self._http_esp32("POST", "/api/drawers/drawer-1/tare", body_json())
                        return st, "application/json", raw
                    except Exception as exc:
                        return err_json(503, "ESP32_OFFLINE", str(exc))
                if not self.sensor_connected:
                    return err_json(409, "TARE_FAILED", "Simulated load cell disconnected")
                self.target_weight_g = 0.0
                self.current_weight_g = 0.0
                self._reconcile_sim_weight()
                self.db.append_event("scale_tared", "simulated", "Simulated scale zeroed to 0.00 g")
                self._capture_and_analyze("scale_tared")
                return ok_json({"ok": True, "action": "tare"})

            if method == "POST" and path == "/api/drawers/drawer-1/calibrate":
                d = body_json()
                if self.mode == "esp32":
                    try:
                        st, raw = self._http_esp32("POST", "/api/drawers/drawer-1/calibrate", d)
                        return st, "application/json", raw
                    except Exception as exc:
                        return err_json(503, "ESP32_OFFLINE", str(exc))
                known = float(d.get("known_weight_g", 0))
                if known <= 0.5 or known > 5000.0:
                    return err_json(400, "VALIDATION_ERROR", "known_weight_g must be 0.5..5000.0")
                cal = self.db.get_settings().get("calibration", {})
                cal["calibrated"] = True
                cal["calibration_ts"] = int(time.time())
                self.db.put_setting("calibration", cal)
                self.db.append_event("sensor_calibrated", "simulated", f"Simulated calibration with {known:.1f} g mass")
                return ok_json({"ok": True, "calibration_factor": cal.get("calibration_factor", 420.5)})

            if method == "POST" and path == "/api/drawers/drawer-1/lighting":
                d = body_json()
                if self.mode == "esp32":
                    try:
                        st, raw = self._http_esp32("POST", "/api/drawers/drawer-1/lighting", d)
                        return st, "application/json", raw
                    except Exception as exc:
                        return err_json(503, "ESP32_OFFLINE", str(exc))
                on = bool(d.get("on", True))
                br = int(d.get("brightness", 85))
                self.led_on = on and br > 0
                self.led_brightness = br if self.led_on else 0
                return ok_json({"ok": True})

            if method == "POST" and path == "/api/drawers/drawer-1/refresh":
                self.tick()
                return self.handle_request("GET", "/api/drawers/drawer-1")

            if method == "GET" and path == "/api/inventory":
                search = qs.get("search", [""])[0]
                cat = qs.get("category", [""])[0]
                return ok_json({"ok": True, "items": self.db.list_items(search=search, category=cat)})

            if method == "POST" and path == "/api/inventory":
                d = body_json()
                name = str(d.get("name", "")).strip()
                if not name:
                    return err_json(400, "VALIDATION_ERROR", "name is required")
                item_id = self.db.next_item_id()
                qty = max(0, int(d.get("quantity", 0)))
                uw = max(0.0, float(d.get("unit_weight_g", 0.0)))
                it = {
                    "id": item_id,
                    "drawer_id": "drawer-1",
                    "name": name,
                    "category": d.get("category", "Miscellaneous"),
                    "description": d.get("description", ""),
                    "quantity": qty,
                    "unit_weight_g": uw,
                    "measured_weight_g": round(qty * uw, 2),
                    "min_threshold": max(0, int(d.get("min_threshold", 0))),
                    "confidence": 1.0,
                    "source": "user_verified",
                    "needs_verification": False,
                    "updated_at": int(time.time()),
                }
                self.db.upsert_item(it)
                if d.get("assign_active", False):
                    self.db.update_drawer("drawer-1", active_item_id=item_id)
                self.db.append_event("item_added", "user", f"Added item {name} (qty {qty})", item_id)
                return ok_json({"ok": True, "id": item_id}, 201)

            if path.startswith("/api/inventory/"):
                rest = path[len("/api/inventory/"):]
                parts = rest.split("/", 1)
                item_id = parts[0]
                sub = parts[1] if len(parts) > 1 else ""
                item = self.db.get_item(item_id)

                if method == "PUT" and sub == "":
                    if not item:
                        return err_json(404, "ITEM_NOT_FOUND", "Item not found")
                    d = body_json()
                    for k in ("name", "category", "description"):
                        if k in d:
                            item[k] = d[k]
                    if "quantity" in d:
                        item["quantity"] = max(0, int(d["quantity"]))
                        item["source"] = "user_verified"
                        item["confidence"] = 1.0
                        item["needs_verification"] = False
                        self.db.append_event("manual_correction", "user", f"Updated {item['name']} qty to {item['quantity']}", item_id)
                    if "unit_weight_g" in d:
                        item["unit_weight_g"] = max(0.0, float(d["unit_weight_g"]))
                    if "min_threshold" in d:
                        item["min_threshold"] = max(0, int(d["min_threshold"]))
                    if d.get("assign_active"):
                        self.db.update_drawer("drawer-1", active_item_id=item_id)
                    item["updated_at"] = int(time.time())
                    self.db.upsert_item(item)
                    return ok_json({"ok": True})

                if method == "DELETE" and sub == "":
                    if not self.db.delete_item(item_id):
                        return err_json(404, "ITEM_NOT_FOUND", "Item not found")
                    self.db.append_event("item_removed", "user", f"Deleted item {item_id}", item_id)
                    return ok_json({"ok": True})

                if method == "POST" and sub == "verify":
                    if not item:
                        return err_json(404, "ITEM_NOT_FOUND", "Item not found")
                    d = body_json()
                    if "quantity" in d:
                        item["quantity"] = max(0, int(d["quantity"]))
                    item["source"] = "user_verified"
                    item["confidence"] = 1.0
                    item["needs_verification"] = False
                    item["updated_at"] = int(time.time())
                    self.db.upsert_item(item)
                    self.db.append_event("manual_correction", "user", f"Verified {item['name']} (qty {item['quantity']})", item_id)
                    return ok_json({"ok": True})

                if method == "POST" and sub == "reference":
                    if not item:
                        return err_json(404, "ITEM_NOT_FOUND", "Item not found")
                    if len(body_bytes) < 4 or body_bytes[:2] != b"\xff\xd8":
                        return err_json(400, "REFERENCE_UPLOAD_ERROR", "Expected JPEG bytes")
                    self.db.store_ref_image(item_id, body_bytes)
                    return ok_json({"ok": True, "path": f"/api/inventory/{item_id}/reference"}, 201)

                if method == "GET" and sub == "reference":
                    data = self.db.get_ref_image_bytes(item_id)
                    if data is None:
                        return err_json(404, "NOT_FOUND", "Reference photo not found")
                    return 200, "image/jpeg", data

            if method == "GET" and path == "/api/camera/status":
                latest = self.db.get_latest_capture()
                return ok_json({
                    "ok": True,
                    "device_id": "dargy-cam-1",
                    "registered": self.cam_online,
                    "online": self.cam_online,
                    "ip": self.cam_ip or "127.0.0.1",
                    "camera_model": "OV2640-160 (Hub Sim)" if self.mode == "sim" else "OV2640-160",
                    "firmware_version": "0.3.0-hub",
                    "last_seen_age_ms": 500,
                    "rssi": self.cam_rssi,
                    "free_heap": 148000,
                    "free_psram": self.cam_free_psram,
                    "last_error": self.cam_last_error,
                    "capture_pending": False,
                    "latest_capture_id": latest["id"] if latest else "",
                    "latest_capture_ts": latest["ts"] if latest else 0,
                    "external_cv_enabled": True,
                    "external_cv_available": True,
                    "stream_available": self.mode == "sim" or bool(self.active_cam_stream_base()),
                })

            if method == "POST" and path == "/api/camera/capture":
                try:
                    res = self._capture_and_analyze("manual")
                    return ok_json({"ok": True, "request_id": res["capture"]["id"], "status": "captured"}, 202)
                except Exception as exc:
                    return err_json(503, "CAMERA_UNAVAILABLE", str(exc))

            if method == "GET" and path == "/api/camera/latest.jpg":
                latest = self.db.get_latest_capture()
                if not latest or not Path(latest["path"]).exists():
                    return err_json(404, "NOT_FOUND", "No capture yet")
                return 200, "image/jpeg", Path(latest["path"]).read_bytes()

            if method == "GET" and path == "/api/camera/annotated.jpg":
                latest = self.db.get_latest_capture()
                if not latest:
                    return err_json(404, "NOT_FOUND", "No capture yet")
                ann = latest.get("annotated_path")
                if ann and Path(ann).exists():
                    return 200, "image/jpeg", Path(ann).read_bytes()
                return 200, "image/jpeg", Path(latest["path"]).read_bytes()

            if method == "GET" and path.startswith("/api/camera/captures/") and path.endswith(".jpg"):
                cid = path[len("/api/camera/captures/"):-4]
                cap = self.db.get_capture(cid)
                if not cap or not Path(cap["path"]).exists():
                    return err_json(404, "NOT_FOUND", "Capture not found")
                return 200, "image/jpeg", Path(cap["path"]).read_bytes()

            if method == "GET" and path == "/api/recognition/history":
                return ok_json({"ok": True, "history": self.db.list_recognitions()})

            if method == "POST" and path.startswith("/api/recognition/") and path.endswith("/verify"):
                rid = path[len("/api/recognition/"):-len("/verify")]
                d = body_json()
                if self.db.verify_recognition(rid, d.get("category", "Unknown"), d.get("item_id")):
                    self.db.append_event("recognition_verified", "user", f"Verified {rid} as {d.get('category', 'Unknown')}")
                    return ok_json({"ok": True})
                return err_json(404, "NOT_FOUND", "Recognition record not found")

            if method == "GET" and path == "/api/events":
                return ok_json({"ok": True, "events": self.db.list_events(limit=200)})

            if method == "GET" and path == "/api/settings":
                return ok_json({"ok": True, "settings": self.db.get_settings()})

            if method == "PUT" and path == "/api/settings":
                d = body_json()
                settings = self.db.get_settings()
                if "device_name" in d and d["device_name"]:
                    self.db.put_setting("device_name", d["device_name"])
                for sec in ("network", "sensor", "lighting", "camera"):
                    if sec in d and isinstance(d[sec], dict):
                        cur = settings.get(sec, {})
                        for k, v in d[sec].items():
                            if k == "sta_pass":
                                cur["sta_password_configured"] = bool(v)
                            else:
                                cur[k] = v
                        self.db.put_setting(sec, cur)
                return ok_json({"ok": True, "settings": self.db.get_settings()})

            if method == "GET" and path == "/api/backup":
                return ok_json(self.db.export_backup())

            if method == "POST" and path == "/api/restore":
                try:
                    self.db.import_restore(body_json())
                    self.db.append_event("backup_restored", "user", "Restored SQLite inventory backup")
                    return ok_json({"ok": True})
                except Exception as exc:
                    return err_json(400, "RESTORE_FAILED", str(exc))

            if method == "POST" and path == "/api/sim/state":
                if self.mode != "sim":
                    return err_json(403, "SIMULATION_DISABLED", "Hub is running in real ESP32 bridge mode")
                d = body_json()
                if "weight_g" in d:
                    self.target_weight_g = max(-500.0, min(5000.0, float(d["weight_g"])))
                    self.current_weight_g = self.target_weight_g
                    self._reconcile_sim_weight()
                if "drawer_open" in d:
                    new_open = bool(d["drawer_open"])
                    if new_open != self.drawer_open:
                        self.drawer_open = new_open
                        self.led_on = new_open
                        self.led_brightness = 85 if new_open else 0
                        self.db.append_event("drawer_opened" if new_open else "drawer_closed", "simulated", "Simulated MC-31 transition")
                        self._capture_and_analyze("drawer_open_settled" if new_open else "drawer_closed_settled")
                if "sensor_connected" in d:
                    self.sensor_connected = bool(d["sensor_connected"])
                return ok_json({"ok": True, "source": "simulated"})

            return err_json(404, "NOT_FOUND", "Endpoint not found")


class HubWsServer:
    """Minimal RFC-6455 WebSocket broadcaster."""

    def __init__(self, host: str, port: int, app: LaptopHubApp):
        self.host = host
        self.port = port
        self.app = app
        self.clients: List[socket.socket] = []
        self.lock = threading.Lock()
        self.running = False

    def start(self) -> None:
        self.running = True
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((self.host, self.port))
        srv.listen(8)
        threading.Thread(target=self._accept_loop, args=(srv,), daemon=True).start()
        threading.Thread(target=self._loop, daemon=True).start()

    def _accept_loop(self, srv: socket.socket) -> None:
        while self.running:
            try:
                conn, _ = srv.accept()
                threading.Thread(target=self._handshake, args=(conn,), daemon=True).start()
            except OSError:
                break

    def _handshake(self, conn: socket.socket) -> None:
        try:
            raw = conn.recv(2048).decode("utf-8", errors="ignore")
            ws_key = ""
            for line in raw.split("\r\n"):
                if line.lower().startswith("sec-websocket-key:"):
                    ws_key = line.split(":", 1)[1].strip()
                    break
            if not ws_key:
                conn.close()
                return
            accept = base64.b64encode(hashlib.sha1((ws_key + WS_GUID).encode("utf-8")).digest()).decode("ascii")
            conn.sendall((
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
            ).encode("ascii"))
            with self.lock:
                self.clients.append(conn)
                self.app.ws_clients = len(self.clients)
            self._send_text(conn, self.app.telemetry_ws_payload())
        except OSError:
            conn.close()

    @staticmethod
    def _send_text(conn: socket.socket, text: str) -> bool:
        data = text.encode("utf-8")
        hdr = bytearray([0x81])
        if len(data) < 126:
            hdr.append(len(data))
        else:
            hdr.append(126)
            hdr.extend(struct.pack("!H", len(data)))
        try:
            conn.sendall(bytes(hdr) + data)
            return True
        except OSError:
            return False

    def _loop(self) -> None:
        while self.running:
            time.sleep(1.0)
            self.app.tick()
            payload = self.app.telemetry_ws_payload()
            with self.lock:
                alive = []
                for c in self.clients:
                    if self._send_text(c, payload):
                        alive.append(c)
                    else:
                        try:
                            c.close()
                        except OSError:
                            pass
                self.clients = alive
                self.app.ws_clients = len(alive)


def make_handler(app: LaptopHubApp):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format: str, *args: Any) -> None:
            return

        def _stream_mjpeg(self) -> None:
            # Direct ESP32-CAM proxy when available, else simulated ~5 FPS MJPEG
            base = app.active_cam_stream_base()
            if app.mode == "esp32" and base:
                try:
                    with urllib.request.urlopen(base + "/stream", timeout=5.0) as upstream:
                        self.send_response(200)
                        self.send_header("Content-Type", upstream.headers.get("Content-Type", "multipart/x-mixed-replace; boundary=dargyframe"))
                        self.send_header("Cache-Control", "no-store")
                        self.end_headers()
                        while True:
                            chunk = upstream.read(4096)
                            if not chunk:
                                break
                            self.wfile.write(chunk)
                            self.wfile.flush()
                    return
                except Exception:
                    pass

            self.send_response(200)
            self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=dargyframe")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                while True:
                    jpg = app.render_live_frame_jpeg()
                    hdr = f"--dargyframe\r\nContent-Type: image/jpeg\r\nContent-Length: {len(jpg)}\r\n\r\n".encode("ascii")
                    self.wfile.write(hdr + jpg + b"\r\n")
                    self.wfile.flush()
                    time.sleep(0.25)
            except (BrokenPipeError, ConnectionResetError, OSError):
                return

        def _dispatch(self, method: str) -> None:
            if method == "GET" and self.path.split("?")[0] == "/api/camera/stream":
                self._stream_mjpeg()
                return
            length = int(self.headers.get("Content-Length", "0") or 0)
            body = self.rfile.read(length) if length > 0 else b""
            status, ctype, resp = app.handle_request(method, self.path, body)
            self.send_response(status)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(resp)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(resp)

        def do_GET(self) -> None:
            self._dispatch("GET")

        def do_POST(self) -> None:
            self._dispatch("POST")

        def do_PUT(self) -> None:
            self._dispatch("PUT")

        def do_DELETE(self) -> None:
            self._dispatch("DELETE")

    return Handler


def main() -> None:
    parser = argparse.ArgumentParser(description="Dargy Hybrid Laptop Hub Server")
    parser.add_argument("--mode", choices=["sim", "esp32"], default="sim")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8090)
    parser.add_argument("--ws-port", type=int, default=8091)
    parser.add_argument("--esp32-url", default="http://192.168.4.1")
    parser.add_argument("--cam-url", default="")
    parser.add_argument("--db-path", default=str(ROOT / "data" / "hub" / "dargy.db"))
    args = parser.parse_args()

    media_dir = Path(args.db_path).parent / "media"
    db = HubDatabase(Path(args.db_path), media_dir)
    app = LaptopHubApp(db, mode=args.mode, ws_port=args.ws_port, esp32_url=args.esp32_url, cam_url=args.cam_url)

    ws_srv = HubWsServer(args.host, args.ws_port, app)
    ws_srv.start()
    http_srv = ThreadingHTTPServer((args.host, args.port), make_handler(app))
    print(f"Dargy Hybrid Laptop Hub running at http://{args.host}:{args.port} (WS :{args.ws_port}, mode={args.mode})")
    print(f"SQLite DB: {args.db_path}")
    try:
        http_srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        ws_srv.running = False
        http_srv.server_close()
        db.close()


if __name__ == "__main__":
    main()

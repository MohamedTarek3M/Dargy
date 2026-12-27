"""Interactive Dargy Dashboard Demo Server.

Serves the exact production ESP32 web dashboard from dashboard/src/ backed by
a local in-memory simulation of the Dargy REST API and RFC-6455 WebSocket
telemetry stream (clearly marked simulation_mode=true / source='simulated').

Usage:
    python scripts/demo_dashboard_server.py [--port 8090] [--ws-port 8091]
"""

from __future__ import annotations

import argparse
import base64
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import math
from pathlib import Path
import random
import socket
import struct
import threading
import time
from typing import Any, Dict, List, Optional, Tuple
from urllib.parse import parse_qs, urlparse

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
DASHBOARD_SRC = ROOT / "dashboard" / "src"
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def render_simulated_drawer_jpeg(
    drawer_open: bool,
    led_on: bool,
    led_brightness: int,
    active_item_name: str,
    qty: int,
    weight_g: float,
    capture_id: str,
) -> bytes:
    """Render a realistic 640x480 simulated OV2640 overhead drawer snapshot."""
    w, h = 640, 480
    lit_scale = (0.42 + 0.58 * (led_brightness / 100.0)) if led_on else 0.24
    bg = tuple(int(c * lit_scale) for c in (28, 35, 48))
    img = Image.new("RGB", (w, h), bg)
    draw = ImageDraw.Draw(img)

    # Outer aluminum drawer walls & inner ESD foam tray
    draw.rectangle([18, 42, w - 18, h - 38], outline=tuple(int(c * lit_scale) for c in (95, 112, 138)), width=4)
    draw.rectangle([30, 54, w - 30, h - 50], fill=tuple(int(c * lit_scale) for c in (22, 28, 39)))
    # Tray divider compartments
    div_c = tuple(int(c * lit_scale) for c in (55, 68, 90))
    draw.line([(w // 2, 54), (w // 2, h - 50)], fill=div_c, width=3)
    draw.line([(30, h // 2), (w - 30, h // 2)], fill=div_c, width=3)

    # Render realistic component silhouettes matching qty
    item_count = max(0, min(24, qty))
    rng = random.Random(hash(active_item_name) & 0xFFFF)
    is_brass = "brass" in active_item_name.lower() or "standoff" in active_item_name.lower()
    for i in range(item_count):
        col = i % 6
        row = i // 6
        cx = 76 + col * 92 + rng.randint(-10, 10)
        cy = 96 + row * 82 + rng.randint(-8, 8)
        if is_brass:
            body = tuple(int(c * lit_scale) for c in (212, 168, 66))
            edge = tuple(int(c * lit_scale) for c in (250, 218, 120))
            hole = tuple(int(c * lit_scale) for c in (42, 46, 56))
            draw.rectangle([cx - 12, cy - 7, cx + 12, cy + 7], fill=body, outline=edge)
            draw.ellipse([cx - 4, cy - 4, cx + 4, cy + 4], fill=hole)
        else:
            body = tuple(int(c * lit_scale) for c in (82, 178, 232))
            draw.rounded_rectangle([cx - 14, cy - 6, cx + 14, cy + 6], radius=4, fill=body, outline=(225, 240, 255))

    # Clean telemetry watermark strips (inset to stay legible at any resize)
    draw.rectangle([0, 0, w, 30], fill=(10, 15, 28))
    draw.text((16, 9), f"[SIMULATED OV2640] {capture_id}  |  {active_item_name}", fill=(251, 191, 36))
    draw.rectangle([0, h - 28, w, h], fill=(10, 15, 28))
    door_txt = "OPEN" if drawer_open else "CLOSED"
    led_txt = f"LED {led_brightness}%" if led_on else "LED OFF"
    draw.text((16, h - 19), f"Drawer: {door_txt}  |  {led_txt}  |  Weight: {weight_g:.2f}g  |  Est Qty: {qty}", fill=(214, 224, 236))

    buf = io.BytesIO()
    img.save(buf, format="JPEG", quality=85)
    return buf.getvalue()


class DemoDargyBackend:
    """Thread-safe simulated Dargy backend honoring the exact ESP32 REST/WS contract."""

    def __init__(self, ws_port: int = 8091):
        self.lock = threading.RLock()
        self.start_ts = time.time()
        self.ws_port = ws_port
        self.http_requests = 0
        self.ws_clients = 0
        self.next_item_seq = 5
        self.next_evt_seq = 6
        self.next_cap_seq = 2

        self.settings: Dict[str, Any] = {
            "device_name": "Dargy-Demo",
            "network": {
                "mode": "ap_sta",
                "sta_ssid": "Workshop-WiFi",
                "sta_password_configured": True,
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
                "calibrated": True,
                "calibration_factor": 420.5,
                "tare_offset": 14820,
                "calibration_ts": int(time.time()) - 3600,
            },
            "sensor": {
                "ema_alpha": 0.3,
                "stability_band_g": 0.5,
                "stability_samples": 8,
                "deadband_g": 0.4,
                "reed_open_high": True,
                "simulation_mode": True,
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
                "external_cv_enabled": False,
                "external_cv_url": "",
            },
        }

        now_s = int(time.time())
        self.drawer: Dict[str, Any] = {
            "id": "drawer-1",
            "name": "Main Storage Drawer",
            "active_item_id": "item-0001",
            "empty_container_g": 0.0,
            "last_capture_id": "cap-0001",
            "last_activity_ts": now_s - 45,
        }

        self.items: List[Dict[str, Any]] = [
            {
                "id": "item-0001",
                "drawer_id": "drawer-1",
                "name": "M4 Brass Standoffs (12mm)",
                "category": "Electronics",
                "description": "Hex female-female PCB standoffs",
                "quantity": 12,
                "unit_weight_g": 10.0,
                "measured_weight_g": 120.0,
                "min_threshold": 5,
                "ref_image_url": "/api/inventory/item-0001/reference",
                "confidence": 0.96,
                "source": "weight_estimated",
                "needs_verification": False,
                "updated_at": now_s - 45,
            },
            {
                "id": "item-0002",
                "drawer_id": "drawer-1",
                "name": "Ballpoint Pens (Blue)",
                "category": "Stationery",
                "description": "Medium 0.7mm office pens",
                "quantity": 6,
                "unit_weight_g": 8.5,
                "measured_weight_g": 51.0,
                "min_threshold": 4,
                "ref_image_url": None,
                "confidence": 1.0,
                "source": "user_verified",
                "needs_verification": False,
                "updated_at": now_s - 900,
            },
            {
                "id": "item-0003",
                "drawer_id": "drawer-1",
                "name": "M5 Stainless Hex Nuts",
                "category": "Tools",
                "description": "DIN 934 stainless fasteners",
                "quantity": 25,
                "unit_weight_g": 3.2,
                "measured_weight_g": 80.0,
                "min_threshold": 15,
                "ref_image_url": None,
                "confidence": 0.92,
                "source": "weight_estimated",
                "needs_verification": False,
                "updated_at": now_s - 1800,
            },
            {
                "id": "item-0004",
                "drawer_id": "drawer-1",
                "name": "Ceramic Capacitors 100nF",
                "category": "Electronics",
                "description": "50V X7R ceramic disc batch (low unit weight)",
                "quantity": 40,
                "unit_weight_g": 0.18,
                "measured_weight_g": 7.2,
                "min_threshold": 25,
                "ref_image_url": None,
                "confidence": 0.48,
                "source": "weight_estimated",
                "needs_verification": True,
                "updated_at": now_s - 320,
            },
        ]

        self.events: List[Dict[str, Any]] = [
            {"id": "evt-0001", "ts": now_s - 1800, "drawer_id": "drawer-1", "type": "system_boot", "source": "system", "detail": "Dargy demo environment initialized", "item_id": None, "delta_g": 0.0, "delta_qty": 0},
            {"id": "evt-0002", "ts": now_s - 900, "drawer_id": "drawer-1", "type": "manual_correction", "source": "user", "detail": "User verified Ballpoint Pens (Blue) (qty 6)", "item_id": "item-0002", "delta_g": 0.0, "delta_qty": 0},
            {"id": "evt-0003", "ts": now_s - 320, "drawer_id": "drawer-1", "type": "verification_required", "source": "simulated", "detail": "Ceramic Capacitors 100nF near 5kg load-cell resolution floor; confirm count", "item_id": "item-0004", "delta_g": 1.1, "delta_qty": 6},
            {"id": "evt-0004", "ts": now_s - 60, "drawer_id": "drawer-1", "type": "camera_captured", "source": "camera", "detail": "Captured cap-0001 (trigger=drawer_open_settled)", "item_id": None, "delta_g": 0.0, "delta_qty": 0},
            {"id": "evt-0005", "ts": now_s - 45, "drawer_id": "drawer-1", "type": "quantity_increased", "source": "simulated", "detail": "M4 Brass Standoffs (12mm): qty 10 -> 12 (delta +20.00g, conf 96%)", "item_id": "item-0001", "delta_g": 20.0, "delta_qty": 2},
        ]

        # Sensor state
        self.target_weight_g = 120.0
        self.current_weight_g = 120.0
        self.drawer_open = False
        self.sensor_connected = True
        self.led_on = False
        self.led_brightness = 0
        self.samples: List[Dict[str, Any]] = []

        # Seed 30 recent samples for an immediate live chart
        now_ms = int(time.time() * 1000)
        for i in range(30):
            t = now_ms - (30 - i) * 500
            w = 100.0 if i < 12 else (112.0 if i < 15 else 120.0 + math.sin(i * 0.5) * 0.05)
            self.samples.append({
                "ts_ms": t,
                "raw": self._grams_to_raw(w),
                "weight_g": round(w, 2),
                "stable": i >= 18,
            })

        # Captures & reference thumbnails
        self.captures: Dict[str, bytes] = {}
        self.capture_meta: List[Dict[str, Any]] = []
        self.ref_images: Dict[str, bytes] = {}
        self.recognitions: List[Dict[str, Any]] = []

        init_jpg = render_simulated_drawer_jpeg(
            False, True, 85, "M4 Brass Standoffs (12mm)", 12, 120.0, "cap-0001"
        )
        self.captures["cap-0001"] = init_jpg
        self.capture_meta.append({
            "id": "cap-0001",
            "drawer_id": "drawer-1",
            "size_bytes": len(init_jpg),
            "trigger": "drawer_open_settled",
            "ts": now_s - 60,
        })
        self.ref_images["item-0001"] = init_jpg
        self.recognitions.append({
            "id": "rec-cap-0001",
            "capture_id": "cap-0001",
            "drawer_id": "drawer-1",
            "status": "needs_verification",
            "predicted_category": "Electronics",
            "predicted_item_id": "item-0001",
            "confidence": 0.45,
            "engine": "local_context",
            "external_cv_available": False,
            "verified_by_user": False,
            "ts": now_s - 60,
        })

    def _grams_to_raw(self, grams: float) -> int:
        cal = self.settings["calibration"]["calibration_factor"]
        tare = self.settings["calibration"]["tare_offset"]
        return int(round(tare + grams * cal))

    def _find_item(self, item_id: str) -> Optional[Dict[str, Any]]:
        for it in self.items:
            if it["id"] == item_id:
                return it
        return None

    def _append_event(self, ev_type: str, source: str, detail: str, item_id: Optional[str] = None, delta_g: float = 0.0, delta_qty: int = 0) -> None:
        ev = {
            "id": f"evt-{self.next_evt_seq:04d}",
            "ts": int(time.time()),
            "drawer_id": "drawer-1",
            "type": ev_type,
            "source": source,
            "detail": detail,
            "item_id": item_id,
            "delta_g": round(delta_g, 2),
            "delta_qty": delta_qty,
        }
        self.next_evt_seq += 1
        self.events.append(ev)
        if len(self.events) > 200:
            self.events = self.events[-200:]

    def tick_sensors(self) -> None:
        with self.lock:
            if not self.sensor_connected:
                return
            jitter = random.uniform(-0.04, 0.04)
            self.current_weight_g = round(self.current_weight_g + (self.target_weight_g - self.current_weight_g) * 0.65 + jitter, 2)
            now_ms = int(time.time() * 1000)
            stable = abs(self.target_weight_g - self.current_weight_g) <= 0.2
            self.samples.append({
                "ts_ms": now_ms,
                "raw": self._grams_to_raw(self.current_weight_g),
                "weight_g": self.current_weight_g,
                "stable": stable,
            })
            if len(self.samples) > 120:
                self.samples = self.samples[-120:]

    def _reconcile_active_item(self) -> None:
        active = self._find_item(self.drawer.get("active_item_id") or "")
        if not active or active["unit_weight_g"] <= 0:
            return
        est_qty = max(0, int(round(max(0.0, self.target_weight_g) / active["unit_weight_g"])))
        prev_qty = active["quantity"]
        delta_qty = est_qty - prev_qty
        delta_g = self.target_weight_g - active["measured_weight_g"]
        if abs(delta_g) < self.settings["sensor"]["deadband_g"]:
            return
        active["quantity"] = est_qty
        active["measured_weight_g"] = round(self.target_weight_g, 2)
        active["confidence"] = 0.94
        active["source"] = "simulated"
        active["needs_verification"] = False
        active["updated_at"] = int(time.time())
        if delta_qty != 0:
            self._append_event(
                "quantity_increased" if delta_qty > 0 else "quantity_decreased",
                "simulated",
                f"{active['name']}: qty {prev_qty} -> {est_qty} (delta {delta_g:+.2f}g)",
                active["id"],
                delta_g,
                delta_qty,
            )

    def _perform_capture(self, trigger: str) -> Dict[str, Any]:
        cap_id = f"cap-{self.next_cap_seq:04d}"
        self.next_cap_seq += 1
        active = self._find_item(self.drawer.get("active_item_id") or "")
        name = active["name"] if active else "Unassigned Drawer"
        qty = active["quantity"] if active else 0
        jpg = render_simulated_drawer_jpeg(
            self.drawer_open, self.led_on, self.led_brightness, name, qty, self.current_weight_g, cap_id
        )
        ts_s = int(time.time())
        self.captures[cap_id] = jpg
        self.capture_meta.append({
            "id": cap_id,
            "drawer_id": "drawer-1",
            "size_bytes": len(jpg),
            "trigger": trigger,
            "ts": ts_s,
        })
        if len(self.capture_meta) > 5:
            old = self.capture_meta.pop(0)
            self.captures.pop(old["id"], None)
        self.drawer["last_capture_id"] = cap_id
        self.drawer["last_activity_ts"] = ts_s

        rec = {
            "id": f"rec-{cap_id}",
            "capture_id": cap_id,
            "drawer_id": "drawer-1",
            "status": "needs_verification",
            "predicted_category": active["category"] if active else "Unknown",
            "predicted_item_id": active["id"] if active else None,
            "confidence": 0.45 if active else 0.0,
            "engine": "local_context",
            "external_cv_available": False,
            "verified_by_user": False,
            "ts": ts_s,
        }
        self.recognitions.append(rec)
        self.recognitions = self.recognitions[-20:]
        self._append_event("camera_captured", "camera", f"Captured {cap_id} ({len(jpg)} B, trigger={trigger})")
        return rec

    def telemetry_ws_payload(self) -> str:
        with self.lock:
            stable = self.samples[-1]["stable"] if self.samples else True
            return json.dumps({
                "event": "telemetry",
                "ts": int(time.time() * 1000),
                "source": "simulated",
                "drawer_id": "drawer-1",
                "weight_g": self.current_weight_g,
                "net_weight_g": self.current_weight_g,
                "raw": self._grams_to_raw(self.current_weight_g),
                "stable": stable,
                "sensor_connected": self.sensor_connected,
                "health": "simulated" if self.sensor_connected else "disconnected",
                "drawer_open": self.drawer_open,
                "led_on": self.led_on,
                "led_brightness": self.led_brightness,
                "camera_online": True,
            })

    def handle_request(
        self,
        method: str,
        raw_path: str,
        body_bytes: bytes = b"",
    ) -> Tuple[int, str, bytes]:
        parsed = urlparse(raw_path)
        path = parsed.path
        qs = parse_qs(parsed.query)

        with self.lock:
            self.http_requests += 1

            # Static Dashboard Assets
            if method == "GET" and path in ("/", "/index.html"):
                return 200, "text/html; charset=utf-8", (DASHBOARD_SRC / "index.html").read_bytes()
            if method == "GET" and path in ("/demo", "/demo.html"):
                return 200, "text/html; charset=utf-8", (ROOT / "dashboard" / "demo.html").read_bytes()
            if method == "GET" and path == "/app.css":
                return 200, "text/css; charset=utf-8", (DASHBOARD_SRC / "app.css").read_bytes()
            if method == "GET" and path == "/app.js":
                return 200, "application/javascript; charset=utf-8", (DASHBOARD_SRC / "app.js").read_bytes()

            def ok_json(obj: Any, status: int = 200) -> Tuple[int, str, bytes]:
                return status, "application/json", json.dumps(obj).encode("utf-8")

            def err_json(status: int, code: str, msg: str) -> Tuple[int, str, bytes]:
                return status, "application/json", json.dumps({"ok": False, "error": {"code": code, "message": msg}}).encode("utf-8")

            def body_json() -> Dict[str, Any]:
                if not body_bytes:
                    return {}
                return json.loads(body_bytes.decode("utf-8"))

            if method == "GET" and path == "/api/health":
                return ok_json({
                    "ok": True,
                    "device_name": self.settings["device_name"],
                    "firmware_version": "0.2.0-demo",
                    "uptime_ms": int((time.time() - self.start_ts) * 1000),
                    "free_heap": 182400,
                    "storage_healthy": True,
                    "simulation_mode": True,
                    "power": {"monitoring_available": False, "battery_percent": None, "voltage_v": None},
                })

            if method == "GET" and path == "/api/dashboard":
                latest = self.capture_meta[-1] if self.capture_meta else None
                stable = self.samples[-1]["stable"] if self.samples else True
                return ok_json({
                    "ok": True,
                    "ts": int(time.time()),
                    "ws_port": self.ws_port,
                    "simulation_mode": True,
                    "source": "simulated",
                    "summary": {
                        "registered_item_types": len(self.items),
                        "total_estimated_quantity": sum(i["quantity"] for i in self.items),
                        "measured_weight_g": self.current_weight_g,
                        "net_weight_g": self.current_weight_g,
                        "needs_verification_count": sum(1 for i in self.items if i["needs_verification"]),
                    },
                    "system": {
                        "esp32_online": True,
                        "wifi_mode": self.settings["network"]["mode"],
                        "sta_connected": True,
                        "ap_active": True,
                        "ip": "127.0.0.1 (Demo)",
                        "mdns": "dargy.local",
                        "rssi": -52,
                        "free_heap": 182400,
                        "storage_healthy": True,
                        "battery_monitoring_available": False,
                    },
                    "camera": {
                        "online": True,
                        "registered": True,
                        "device_id": "dargy-cam-1",
                        "last_error": "",
                        "latest_image_url": "/api/camera/latest.jpg" if latest else "",
                        "last_capture_ts": latest["ts"] if latest else 0,
                        "external_cv_enabled": self.settings["camera"]["external_cv_enabled"],
                        "external_cv_available": False,
                    },
                    "drawer": {
                        "id": "drawer-1",
                        "name": self.drawer["name"],
                        "open": self.drawer_open,
                        "stable": stable,
                        "sensor_connected": self.sensor_connected,
                        "sensor_health": "simulated" if self.sensor_connected else "disconnected",
                        "led_on": self.led_on,
                        "led_brightness": self.led_brightness,
                        "active_item_id": self.drawer["active_item_id"],
                        "last_activity_ts": self.drawer["last_activity_ts"],
                    },
                    "recent_events": list(reversed(self.events[-5:])),
                })

            if method == "GET" and path == "/api/diagnostics":
                return ok_json({
                    "ok": True,
                    "uptime_ms": int((time.time() - self.start_ts) * 1000),
                    "free_heap": 182400,
                    "min_free_heap": 164200,
                    "max_alloc_heap": 110592,
                    "littlefs_total_bytes": 917504,
                    "littlefs_used_bytes": 148200,
                    "storage_healthy": True,
                    "corruption_recovered": False,
                    "wifi_mode": self.settings["network"]["mode"],
                    "sta_connected": True,
                    "ap_active": True,
                    "ip": "127.0.0.1 (Demo)",
                    "wifi_rssi": -52,
                    "ws_clients": self.ws_clients,
                    "http_requests": self.http_requests,
                    "reset_reason": "power_on",
                    "last_error_code": 0,
                    "last_error_msg": "",
                })

            if method == "GET" and path == "/api/drawers/drawer-1":
                active = self._find_item(self.drawer.get("active_item_id") or "")
                latest = self.capture_meta[-1] if self.capture_meta else None
                stable = self.samples[-1]["stable"] if self.samples else True
                return ok_json({
                    "ok": True,
                    "id": "drawer-1",
                    "name": self.drawer["name"],
                    "source": "simulated",
                    "measured_weight_g": self.current_weight_g,
                    "empty_container_g": 0.0,
                    "net_weight_g": self.current_weight_g,
                    "raw_reading": self._grams_to_raw(self.current_weight_g),
                    "filtered_raw": self._grams_to_raw(self.current_weight_g),
                    "calibrated": self.settings["calibration"]["calibrated"],
                    "stable": stable,
                    "sensor_connected": self.sensor_connected,
                    "sensor_health": "simulated" if self.sensor_connected else "disconnected",
                    "open": self.drawer_open,
                    "led_on": self.led_on,
                    "led_brightness": self.led_brightness,
                    "last_sensor_update_ms": int((time.time() - self.start_ts) * 1000),
                    "last_capture_id": latest["id"] if latest else "",
                    "last_capture_ts": latest["ts"] if latest else 0,
                    "active_item_id": self.drawer["active_item_id"] or "",
                    "estimated_item_count": active["quantity"] if active else 0,
                })

            if method == "GET" and path == "/api/drawers/drawer-1/weight":
                stable = self.samples[-1]["stable"] if self.samples else True
                return ok_json({
                    "ok": True,
                    "drawer_id": "drawer-1",
                    "source": "simulated",
                    "weight_g": self.current_weight_g,
                    "raw": self._grams_to_raw(self.current_weight_g),
                    "stable": stable,
                    "sensor_connected": self.sensor_connected,
                    "samples": self.samples,
                })

            if method == "POST" and path == "/api/drawers/drawer-1/tare":
                if not self.sensor_connected:
                    return err_json(409, "TARE_FAILED", "Simulated load cell disconnected")
                self.target_weight_g = 0.0
                self.current_weight_g = 0.0
                self._reconcile_active_item()
                self._append_event("scale_tared", "simulated", "Simulated scale tared to 0.00g")
                self._perform_capture("scale_tared")
                return ok_json({"ok": True, "action": "tare"})

            if method == "POST" and path == "/api/drawers/drawer-1/calibrate":
                d = body_json()
                known = float(d.get("known_weight_g", 0))
                if known <= 0.5 or known > 5000.0:
                    return err_json(400, "VALIDATION_ERROR", "known_weight_g must be between 0.5 and 5000.0")
                self.settings["calibration"]["calibrated"] = True
                self.settings["calibration"]["calibration_ts"] = int(time.time())
                self._append_event("sensor_calibrated", "simulated", f"Simulated calibration with {known:.1f}g mass")
                return ok_json({"ok": True, "calibration_factor": self.settings["calibration"]["calibration_factor"]})

            if method == "POST" and path == "/api/drawers/drawer-1/lighting":
                d = body_json()
                on = bool(d.get("on", True))
                br = int(d.get("brightness", self.settings["lighting"]["default_brightness"]))
                self.led_on = on and br > 0
                self.led_brightness = br if self.led_on else 0
                return ok_json({"ok": True})

            if method == "POST" and path == "/api/drawers/drawer-1/refresh":
                self.tick_sensors()
                return self.handle_request("GET", "/api/drawers/drawer-1")

            if method == "GET" and path == "/api/inventory":
                search = (qs.get("search", [""])[0]).lower()
                cat = qs.get("category", [""])[0]
                out = []
                for it in self.items:
                    if cat and it["category"] != cat:
                        continue
                    if search and search not in (it["name"] + " " + it["description"] + " " + it["category"]).lower():
                        continue
                    out.append(it)
                return ok_json({"ok": True, "items": out})

            if method == "POST" and path == "/api/inventory":
                d = body_json()
                name = str(d.get("name", "")).strip()
                if not name:
                    return err_json(400, "VALIDATION_ERROR", "name is required")
                item_id = f"item-{self.next_item_seq:04d}"
                self.next_item_seq += 1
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
                    "ref_image_url": None,
                    "confidence": 1.0,
                    "source": "user_verified",
                    "needs_verification": False,
                    "updated_at": int(time.time()),
                }
                self.items.append(it)
                if d.get("assign_active", False):
                    self.drawer["active_item_id"] = item_id
                self._append_event("item_added", "user", f"Registered item: {name} (qty {qty})", item_id)
                return ok_json({"ok": True, "id": item_id}, 201)

            if path.startswith("/api/inventory/"):
                rest = path[len("/api/inventory/"):]
                parts = rest.split("/", 1)
                item_id = parts[0]
                sub = parts[1] if len(parts) > 1 else ""
                item = self._find_item(item_id)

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
                        self._append_event("manual_correction", "user", f"Corrected {item['name']} qty to {item['quantity']}", item_id)
                    if "unit_weight_g" in d:
                        item["unit_weight_g"] = max(0.0, float(d["unit_weight_g"]))
                    if "min_threshold" in d:
                        item["min_threshold"] = max(0, int(d["min_threshold"]))
                    if d.get("assign_active"):
                        self.drawer["active_item_id"] = item_id
                    item["updated_at"] = int(time.time())
                    return ok_json({"ok": True})

                if method == "DELETE" and sub == "":
                    if not item:
                        return err_json(404, "ITEM_NOT_FOUND", "Item not found")
                    self.items = [x for x in self.items if x["id"] != item_id]
                    if self.drawer["active_item_id"] == item_id:
                        self.drawer["active_item_id"] = ""
                    self._append_event("item_removed", "user", f"Removed item {item_id}", item_id)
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
                    self._append_event("manual_correction", "user", f"User verified {item['name']} (qty {item['quantity']})", item_id)
                    return ok_json({"ok": True})

                if method == "POST" and sub == "reference":
                    if not item:
                        return err_json(404, "ITEM_NOT_FOUND", "Item not found")
                    if len(body_bytes) < 4 or len(body_bytes) > 25600 or body_bytes[:2] != b"\xff\xd8":
                        return err_json(400, "REFERENCE_UPLOAD_ERROR", "Invalid or oversized JPEG (>25 KB)")
                    self.ref_images[item_id] = body_bytes
                    item["ref_image_url"] = f"/api/inventory/{item_id}/reference"
                    return ok_json({"ok": True, "path": item["ref_image_url"]}, 201)

                if method == "GET" and sub == "reference":
                    if item_id not in self.ref_images:
                        return err_json(404, "NOT_FOUND", "Reference image not found")
                    return 200, "image/jpeg", self.ref_images[item_id]

            if method == "GET" and path == "/api/camera/status":
                latest = self.capture_meta[-1] if self.capture_meta else None
                return ok_json({
                    "ok": True,
                    "device_id": "dargy-cam-1",
                    "registered": True,
                    "online": True,
                    "ip": "127.0.0.1 (Demo)",
                    "camera_model": "OV2640-160 (Simulated)",
                    "firmware_version": "0.2.0-demo",
                    "last_seen_age_ms": 1200,
                    "rssi": -54,
                    "free_heap": 148000,
                    "free_psram": 3890000,
                    "last_error": "",
                    "capture_pending": False,
                    "latest_capture_id": latest["id"] if latest else "",
                    "latest_capture_ts": latest["ts"] if latest else 0,
                    "external_cv_enabled": self.settings["camera"]["external_cv_enabled"],
                    "external_cv_available": False,
                })

            if method == "POST" and path == "/api/camera/capture":
                rec = self._perform_capture("manual")
                return ok_json({"ok": True, "request_id": rec["capture_id"], "status": "captured"}, 202)

            if method == "GET" and path == "/api/camera/latest.jpg":
                if not self.capture_meta:
                    return err_json(404, "NOT_FOUND", "No capture yet")
                return 200, "image/jpeg", self.captures[self.capture_meta[-1]["id"]]

            if method == "GET" and path.startswith("/api/camera/captures/") and path.endswith(".jpg"):
                cid = path[len("/api/camera/captures/"):-4]
                if cid not in self.captures:
                    return err_json(404, "NOT_FOUND", "Capture not found")
                return 200, "image/jpeg", self.captures[cid]

            if method == "GET" and path == "/api/recognition/history":
                return ok_json({"ok": True, "history": list(reversed(self.recognitions))})

            if method == "POST" and path.startswith("/api/recognition/") and path.endswith("/verify"):
                rid = path[len("/api/recognition/"):-len("/verify")]
                d = body_json()
                for r in self.recognitions:
                    if r["id"] == rid:
                        r["verified_by_user"] = True
                        r["status"] = "verified"
                        r["confidence"] = 1.0
                        if "category" in d:
                            r["predicted_category"] = d["category"]
                        if "item_id" in d:
                            r["predicted_item_id"] = d["item_id"]
                        self._append_event("recognition_verified", "user", f"Verified {rid} as {r['predicted_category']}")
                        return ok_json({"ok": True})
                return err_json(404, "NOT_FOUND", "Recognition record not found")

            if method == "GET" and path == "/api/events":
                return ok_json({"ok": True, "events": list(reversed(self.events))})

            if method == "GET" and path == "/api/settings":
                return ok_json({"ok": True, "settings": self.settings})

            if method == "PUT" and path == "/api/settings":
                d = body_json()
                if "device_name" in d and d["device_name"]:
                    self.settings["device_name"] = d["device_name"]
                for sec in ("network", "sensor", "lighting", "camera"):
                    if sec in d and isinstance(d[sec], dict):
                        for k, v in d[sec].items():
                            if k == "sta_pass":
                                self.settings["network"]["sta_password_configured"] = bool(v)
                            else:
                                self.settings[sec][k] = v
                return ok_json({"ok": True, "settings": self.settings})

            if method == "GET" and path == "/api/backup":
                return ok_json({
                    "schema_version": 1,
                    "exported_at": int(time.time()),
                    "settings": self.settings,
                    "drawers": [self.drawer],
                    "items": self.items,
                })

            if method == "POST" and path == "/api/restore":
                d = body_json()
                if d.get("schema_version") != 1 or not isinstance(d.get("items"), list):
                    return err_json(400, "RESTORE_FAILED", "Invalid backup payload")
                self.items = d["items"]
                if isinstance(d.get("drawers"), list) and d["drawers"]:
                    self.drawer = d["drawers"][0]
                self._append_event("backup_restored", "user", "Restored demo inventory backup")
                return ok_json({"ok": True})

            if method == "POST" and path == "/api/sim/state":
                d = body_json()
                if "weight_g" in d:
                    self.target_weight_g = max(-500.0, min(5000.0, float(d["weight_g"])))
                    self.current_weight_g = self.target_weight_g
                    self._reconcile_active_item()
                if "drawer_open" in d:
                    new_open = bool(d["drawer_open"])
                    if new_open != self.drawer_open:
                        self.drawer_open = new_open
                        if self.settings["lighting"]["auto_on_open"]:
                            self.led_on = new_open
                            self.led_brightness = self.settings["lighting"]["default_brightness"] if new_open else 0
                        self._append_event("drawer_opened" if new_open else "drawer_closed", "simulated", "Simulated MC-31 transition")
                        self._perform_capture("drawer_open_settled" if new_open else "drawer_closed_settled")
                if "sensor_connected" in d:
                    self.sensor_connected = bool(d["sensor_connected"])
                return ok_json({"ok": True, "source": "simulated"})

            return err_json(404, "NOT_FOUND", "Endpoint not found")


class DemoWsServer:
    """Minimal RFC-6455 WebSocket broadcaster so dashboard shows Live (WebSocket)."""

    def __init__(self, host: str, port: int, backend: DemoDargyBackend):
        self.host = host
        self.port = port
        self.backend = backend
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
        threading.Thread(target=self._broadcast_loop, daemon=True).start()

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
            resp = (
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
            )
            conn.sendall(resp.encode("ascii"))
            with self.lock:
                self.clients.append(conn)
                self.backend.ws_clients = len(self.clients)
            self._send_text(conn, self.backend.telemetry_ws_payload())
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

    def _broadcast_loop(self) -> None:
        while self.running:
            time.sleep(1.0)
            self.backend.tick_sensors()
            payload = self.backend.telemetry_ws_payload()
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
                self.backend.ws_clients = len(alive)


def make_http_handler(backend: DemoDargyBackend):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format: str, *args: Any) -> None:
            return

        def _dispatch(self, method: str) -> None:
            length = int(self.headers.get("Content-Length", "0") or 0)
            body = self.rfile.read(length) if length > 0 else b""
            status, ctype, resp_bytes = backend.handle_request(method, self.path, body)
            self.send_response(status)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(resp_bytes)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(resp_bytes)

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
    parser = argparse.ArgumentParser(description="Dargy Dashboard Interactive Demo Server")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8090)
    parser.add_argument("--ws-port", type=int, default=8091)
    args = parser.parse_args()

    backend = DemoDargyBackend(ws_port=args.ws_port)
    ws_srv = DemoWsServer(args.host, args.ws_port, backend)
    ws_srv.start()

    http_srv = ThreadingHTTPServer((args.host, args.port), make_http_handler(backend))
    print(f"Dargy Dashboard Demo running at http://{args.host}:{args.port} (WS :{args.ws_port})")
    print("Note: This is an interactive local simulation (simulation_mode=true).")
    try:
        http_srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        ws_srv.running = False
        http_srv.server_close()


if __name__ == "__main__":
    main()

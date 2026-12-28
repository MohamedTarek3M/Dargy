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
import os
from pathlib import Path
import random
import socket
import struct
import subprocess
import sys
import threading
import time
from typing import Any, Dict, List, Optional, Tuple
from urllib.parse import parse_qs, urlparse
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parent.parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
if str(ROOT / "scripts") not in sys.path:
    sys.path.insert(0, str(ROOT / "scripts"))

from demo_dashboard_server import render_simulated_drawer_jpeg  # noqa: E402
from services.laptop_hub.db import HubDatabase  # noqa: E402
from services.laptop_hub import vision  # noqa: E402
from services import gemini_vision, ollama_vision  # noqa: E402

DASHBOARD_SRC = ROOT / "dashboard" / "src"
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
MAIN_OTA_MAX_BYTES = 0x180000  # 1.5 MB OTA slot
CAM_OTA_MAX_BYTES = 0x200000   # 2.0 MB upload ceiling
MAX_OTA_REQUEST_BYTES = 0x280000


def _parse_multipart_ota(body: bytes, content_type: str) -> Tuple[bytes, str]:
    """Extract (firmware_bytes, optional_cam_ip) from multipart/form-data or raw octet-stream."""
    ct_lower = (content_type or "").lower()
    if "multipart/form-data" not in ct_lower:
        return body, ""
    boundary = ""
    for part in content_type.split(";"):
        part = part.strip()
        if part.lower().startswith("boundary="):
            boundary = part.split("=", 1)[1].strip().strip('"')
            break
    if not boundary:
        return b"", ""
    delim = ("--" + boundary).encode("ascii", errors="ignore")
    fw_bytes = b""
    cam_ip = ""
    for chunk in body.split(delim):
        if not chunk or chunk in (b"--", b"--\r\n", b"\r\n"):
            continue
        if chunk.startswith(b"\r\n"):
            chunk = chunk[2:]
        sep = chunk.find(b"\r\n\r\n")
        if sep < 0:
            continue
        hdr_text = chunk[:sep].decode("utf-8", errors="ignore")
        payload = chunk[sep + 4:]
        if payload.endswith(b"\r\n"):
            payload = payload[:-2]
        hdr_lower = hdr_text.lower()
        if 'name="firmware"' in hdr_lower:
            fw_bytes = payload
        elif 'name="cam_ip"' in hdr_lower:
            cam_ip = payload.decode("utf-8", errors="ignore").strip()
    return fw_bytes, cam_ip


def _build_multipart_firmware(filename: str, fw_bytes: bytes) -> Tuple[str, bytes]:
    boundary = "----DargyHubOta7c41b9e2"
    head = (
        f"--{boundary}\r\n"
        f'Content-Disposition: form-data; name="firmware"; filename="{filename}"\r\n'
        "Content-Type: application/octet-stream\r\n\r\n"
    ).encode("ascii")
    tail = f"\r\n--{boundary}--\r\n".encode("ascii")
    return f"multipart/form-data; boundary={boundary}", head + fw_bytes + tail


def _read_local_cam_token() -> str:
    tok = os.environ.get("DARGY_CAM_TOKEN", "").strip()
    if tok:
        return tok
    local_cfg = ROOT / ".dargy_local.json"
    if local_cfg.is_file():
        try:
            data = json.loads(local_cfg.read_text(encoding="utf-8-sig"))
            return str(data.get("cam_token", "") or "").strip()
        except Exception:
            pass
    return ""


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
            "weight_sensor_enabled": True,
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
            "jpeg_quality": 12,
            "frame_size": "VGA",
            "live_stream_mode": "balanced",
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
        self._ota_build_runner = None
        self._ota_main_bin = ROOT / ".arduino_build" / "main" / "main_controller.ino.bin"
        self._ota_cam_bin = ROOT / ".arduino_build" / "cam" / "camera_controller.ino.bin"
        self.ota_job: Dict[str, Any] = {
            "id": 0,
            "running": False,
            "target": "",
            "stage": "idle",
            "message": "",
            "ok": None,
            "error": "",
            "log_tail": "",
            "started_ts": 0,
            "finished_ts": 0,
            "results": {},
        }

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
        self._last_esp32_logged_state: Optional[bool] = None
        self._last_cam_logged_state: Optional[bool] = None
        self._last_esp32_err_ts: float = 0.0
        self._last_esp32_err_msg: str = ""
        self._last_cam_err_ts: float = 0.0
        self._last_cam_err_msg: str = ""
        self._cam_http_lock = threading.Lock()
        self._ota_active: bool = False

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

    def _weight_sensor_enabled(self) -> bool:
        return bool(self.db.get_settings().get("sensor", {}).get("weight_sensor_enabled", True))

    def _log(self, tag: str, message: str) -> None:
        stamp = time.strftime("%H:%M:%S")
        print(f"[{stamp}] [{tag}] {message}", flush=True)

    def _log_cam_error(self, message: str) -> None:
        now = time.monotonic()
        if message != self._last_cam_err_msg or (now - self._last_cam_err_ts) >= 15.0:
            self._last_cam_err_msg = message
            self._last_cam_err_ts = now
            self._log("CAM", message)

    def _http_esp32(self, method: str, path: str, payload: Optional[Dict[str, Any]] = None, timeout: float = 3.0) -> Tuple[int, bytes]:
        url = self.esp32_url + path
        data = json.dumps(payload).encode("utf-8") if payload is not None else None
        headers = {"Content-Type": "application/json"} if data is not None else {}
        req = urllib.request.Request(url, data=data, headers=headers, method=method)
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read()

    def poll_esp32_once(self) -> None:
        if self.mode != "esp32" or not self.esp32_url or self._ota_active:
            return
        step = "/api/dashboard"
        try:
            _, raw_dash = self._http_esp32("GET", step, timeout=2.5)
            dash = json.loads(raw_dash.decode("utf-8"))
            step = "/api/drawers/drawer-1"
            _, raw_dr = self._http_esp32("GET", step, timeout=2.5)
            dr = json.loads(raw_dr.decode("utf-8"))
            step = "/api/camera/status"
            _, raw_cam = self._http_esp32("GET", step, timeout=2.5)
            cam = json.loads(raw_cam.decode("utf-8"))

            prev_esp = self._last_esp32_logged_state
            prev_cam = self._last_cam_logged_state
            with self.lock:
                self.esp32_online = True
                self.esp32_ip = dash["system"].get("ip", self.esp32_url)
                self.esp32_rssi = int(dash["system"].get("rssi", 0))
                self.esp32_free_heap = int(dash["system"].get("free_heap", 0))
                if self._weight_sensor_enabled():
                    self.current_weight_g = float(dr.get("measured_weight_g", 0.0))
                    self.raw_reading = int(dr.get("raw_reading", 0))
                    self.stable = bool(dr.get("stable", False))
                    self.sensor_connected = bool(dr.get("sensor_connected", False))
                else:
                    self.sensor_connected = False
                    self.stable = True
                self.drawer_open = bool(dr.get("open", False))
                self.led_on = bool(dr.get("led_on", False))
                self.led_brightness = int(dr.get("led_brightness", 0))
                self.cam_online = bool(cam.get("online", False))
                self.cam_ip = cam.get("ip", "")
                self.cam_rssi = int(cam.get("rssi", 0))
                self.cam_free_psram = int(cam.get("free_psram", 0))
                self.cam_last_error = cam.get("last_error", "")
                if self._weight_sensor_enabled():
                    self.db.append_sample(int(time.time() * 1000), self.raw_reading, self.current_weight_g, self.stable, "hardware")

            if prev_esp is not True:
                self._last_esp32_logged_state = True
                self._last_esp32_err_msg = ""
                self._log("ESP32", f"ONLINE via {self.esp32_url} (ip={self.esp32_ip}, rssi={self.esp32_rssi} dBm, heap={self.esp32_free_heap} B)")

            if prev_cam != self.cam_online:
                self._last_cam_logged_state = self.cam_online
                if self.cam_online:
                    self._log("CAM", f"ONLINE at {self.cam_ip or '?'} (rssi={self.cam_rssi} dBm, psram={self.cam_free_psram} B)")
                else:
                    err_info = f" last_error='{self.cam_last_error}'" if self.cam_last_error else ""
                    self._log("CAM", f"OFFLINE (reported by Main ESP32{err_info})")

            # Mirror newly captured image from ESP32 into Laptop SQLite + run CV
            latest_id = cam.get("latest_capture_id", "")
            if latest_id and latest_id != self.last_seen_esp32_cap_id:
                self.last_seen_esp32_cap_id = latest_id
                try:
                    _, jpg = self._http_esp32("GET", "/api/camera/latest.jpg", timeout=4.0)
                    self._store_and_analyze_jpeg(jpg, "esp32_mirror")
                except Exception as exc:
                    self._log_cam_error(f"Mirror failed for {self.esp32_url}/api/camera/latest.jpg ({type(exc).__name__}: {exc})")
        except Exception as exc:
            err_msg = f"OFFLINE polling {self.esp32_url}{step} ({type(exc).__name__}: {exc})"
            now = time.monotonic()
            should_log = (
                self._last_esp32_logged_state is not False
                or err_msg != self._last_esp32_err_msg
                or (now - self._last_esp32_err_ts) >= 15.0
            )
            with self.lock:
                self.esp32_online = False
            self._last_esp32_logged_state = False
            if should_log:
                self._last_esp32_err_msg = err_msg
                self._last_esp32_err_ts = now
                self._log("ESP32", err_msg)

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

    def _live_stream_mode(self) -> str:
        mode = str(self.db.get_settings().get("camera", {}).get("live_stream_mode", "balanced")).strip().lower()
        return "high_speed" if mode == "high_speed" else "balanced"

    def render_live_frame_jpeg(self) -> bytes:
        """Return one live JPEG frame (proxied from ESP32-CAM or simulated)."""
        base = self.active_cam_stream_base()
        if self.mode == "esp32" and base:
            if self._ota_active:
                raise RuntimeError("Camera stream paused during OTA update")
            fast = self._live_stream_mode() == "high_speed"
            suffix = "/jpg?fast=1" if fast else "/jpg"
            timeout = 2.5 if fast else 4.5
            with self._cam_http_lock:
                with urllib.request.urlopen(base + suffix, timeout=timeout) as resp:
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
        known_items = [
            {
                "id": it["id"],
                "name": it["name"],
                "category": it.get("category", ""),
            }
            for it in self.db.list_items()
        ]
        weight_enabled = self._weight_sensor_enabled()
        analysis = vision.analyze_capture(
            jpeg_bytes,
            refs,
            known_items=known_items,
            ai_weight_mode=not weight_enabled,
        )
        est_count = int(analysis.get("object_count_est") or 0)
        est_unit_g = float(analysis.get("estimated_unit_weight_g") or 0.0)
        est_total_g = float(analysis.get("estimated_total_weight_g") or 0.0)
        ts_s = int(time.time())
        if not weight_enabled and est_total_g > 0:
            with self.lock:
                self.current_weight_g = round(est_total_g, 2)
                self.raw_reading = self._grams_to_raw(self.current_weight_g)
                self.stable = True
                self.db.append_sample(int(time.time() * 1000), self.raw_reading, self.current_weight_g, True, "ai_estimated")
            self._log("AI", f"Weight sensor disabled -> est. count={est_count}, unit=~{est_unit_g:g}g, total=~{est_total_g:g}g")
        cap = self.db.store_capture(
            cap_id,
            jpeg_bytes,
            trigger,
            ts=ts_s,
            annotated_jpeg=analysis["annotated_jpeg"],
            object_count_est=est_count,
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
            "object_count_est": est_count,
            "estimated_unit_weight_g": est_unit_g,
            "estimated_total_weight_g": est_total_g,
            "weight_source": "hardware" if weight_enabled else "ai_estimated",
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
                    with self._cam_http_lock:
                        with urllib.request.urlopen(base + "/jpg?hd=1", timeout=8.0) as resp:
                            return self._store_and_analyze_jpeg(resp.read(), trigger)
                except Exception as exc:
                    self._log_cam_error(f"HD snapshot failed at {base}/jpg?hd=1 ({type(exc).__name__}: {exc})")
            if self.esp32_url:
                try:
                    self._http_esp32("POST", "/api/camera/capture", {"drawer_id": "drawer-1"}, timeout=3.0)
                except Exception as exc:
                    self._log_cam_error(f"Capture trigger via {self.esp32_url}/api/camera/capture failed ({type(exc).__name__}: {exc})")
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

    def _forward_firmware_bytes(
        self,
        target: str,
        fw_bytes: bytes,
        headers: Dict[str, str],
        override_cam_ip: str = "",
    ) -> Tuple[int, str, bytes]:
        def ok_json(obj: Any, status: int = 200) -> Tuple[int, str, bytes]:
            return status, "application/json", json.dumps(obj).encode("utf-8")

        def err_json(status: int, code: str, msg: str) -> Tuple[int, str, bytes]:
            return status, "application/json", json.dumps({"ok": False, "error": {"code": code, "message": msg}}).encode("utf-8")

        if self.mode != "esp32":
            return err_json(409, "SIMULATION_MODE", "Connect a physical ESP32 controller (--mode esp32) to flash OTA firmware.")

        hdr_l = {k.lower(): v for k, v in (headers or {}).items()}
        if not fw_bytes:
            return err_json(400, "OTA_FAILED", "No firmware binary uploaded (expected multipart field 'firmware').")
        if fw_bytes[0] != 0xE9:
            return err_json(400, "OTA_FAILED", f"Invalid ESP32 {target} firmware binary (missing 0xE9 header).")
        max_bytes = MAIN_OTA_MAX_BYTES if target == "main" else CAM_OTA_MAX_BYTES
        if len(fw_bytes) > max_bytes:
            return err_json(413, "PAYLOAD_TOO_LARGE", f"Firmware exceeds {max_bytes} byte OTA limit.")

        with self.lock:
            esp32_url = self.esp32_url
            cam_base = self.active_cam_stream_base()

        filename = "main_controller.ino.bin" if target == "main" else "camera_controller.ino.bin"
        ctype, payload = _build_multipart_firmware(filename, fw_bytes)

        req_headers = {
            "Content-Type": ctype,
            "X-Firmware-Size": str(len(fw_bytes)),
        }
        if hdr_l.get("authorization"):
            req_headers["Authorization"] = hdr_l["authorization"]
        elif hdr_l.get("x-dargy-token"):
            req_headers["X-Dargy-Token"] = hdr_l["x-dargy-token"]

        target_urls: List[Tuple[str, Dict[str, str], str]] = []
        if target == "main":
            if not esp32_url:
                return err_json(503, "ESP32_OFFLINE", "Main ESP32 URL is not configured.")
            target_urls.append((esp32_url + "/api/ota/main", dict(req_headers), "main-direct"))
        else:
            override_ip = (override_cam_ip or hdr_l.get("x-target-ip") or "").strip()
            override_ip = override_ip.replace("http://", "").replace("https://", "").split("/", 1)[0]
            cam_token = (hdr_l.get("x-device-token") or _read_local_cam_token()).strip()
            direct_base = f"http://{override_ip}" if override_ip else cam_base
            if direct_base and cam_token:
                # Try direct Laptop -> ESP32-CAM first only when we have a token and TCP:80 is reachable
                parsed_cam = urlparse(direct_base)
                cam_host = parsed_cam.hostname or ""
                cam_port = parsed_cam.port or 80
                can_reach = False
                if cam_host:
                    try:
                        with socket.create_connection((cam_host, cam_port), timeout=1.5):
                            can_reach = True
                    except OSError:
                        can_reach = False
                if can_reach:
                    direct_hdrs = dict(req_headers)
                    direct_hdrs["X-Device-Token"] = cam_token
                    target_urls.append((direct_base + "/update", direct_hdrs, "cam-direct"))
                else:
                    self._log("OTA", f"Direct {direct_base} unreachable; using Main ESP32 proxy")
            if esp32_url:
                # Fallback to Main ESP32 proxy (uses authoritative NVS cam_token)
                proxy_hdrs = dict(req_headers)
                if override_ip:
                    proxy_hdrs["X-Target-IP"] = override_ip
                target_urls.append((esp32_url + "/api/ota/camera", proxy_hdrs, "main-proxy"))
            elif direct_base and not target_urls:
                # No Main ESP32 URL configured — try direct even without local token (camera may be open)
                direct_hdrs = dict(req_headers)
                if cam_token:
                    direct_hdrs["X-Device-Token"] = cam_token
                target_urls.append((direct_base + "/update", direct_hdrs, "cam-direct"))
            if not target_urls:
                return err_json(503, "CAMERA_UNAVAILABLE", "ESP32-CAM IP unknown. Enter its IP manually.")

        self._ota_active = True
        self._log("OTA", f"Starting {target} update ({len(fw_bytes)} B); pausing polling & stream")
        raw = b""
        status = 502
        last_err_resp: Optional[Tuple[int, str, bytes]] = None
        try:
            # Wait briefly for any in-flight /jpg capture to finish so sockets don't collide
            with self._cam_http_lock:
                pass
            time.sleep(0.15)
            for idx, (url, attempt_hdrs, label) in enumerate(target_urls):
                has_fallback = idx < (len(target_urls) - 1)
                self._log("OTA", f"Uploading {target} via {label}: {url}")
                try:
                    req = urllib.request.Request(url, data=payload, headers=attempt_hdrs, method="POST")
                    with urllib.request.urlopen(req, timeout=90.0) as resp:
                        raw = resp.read()
                        status = resp.status
                    self._log("OTA", f"SUCCESS {target} via {label} (HTTP {status}, {len(fw_bytes)} B)")
                    last_err_resp = None
                    break
                except urllib.error.HTTPError as exc:
                    err_body = exc.read()
                    err_status = exc.code
                    err_preview = err_body.decode("utf-8", errors="ignore").strip()[:240]
                    self._log("OTA", f"FAILED {target} via {label}: HTTP {err_status} {err_preview}")
                    if err_body:
                        last_err_resp = (err_status, "application/json", err_body)
                    else:
                        last_err_resp = err_json(err_status, "OTA_FAILED", f"Target returned HTTP {err_status}")
                    if has_fallback and err_status in (401, 502, 503, 504):
                        self._log("OTA", f"Retrying {target} via fallback route...")
                        continue
                    return last_err_resp
                except Exception as exc:
                    self._log("OTA", f"ERROR {target} via {label}: {type(exc).__name__}: {exc}")
                    last_err_resp = err_json(502, "OTA_FAILED", f"OTA transfer failed ({label}): {exc}")
                    if has_fallback:
                        self._log("OTA", f"Retrying {target} via fallback route...")
                        continue
                    return last_err_resp
            if last_err_resp is not None:
                return last_err_resp
        finally:
            self._ota_active = False
            self._log("OTA", f"Finished {target} update; polling & stream resumed")

        with self.lock:
            self.db.append_event("ota_updated", "user", f"OTA updated {target} firmware ({len(fw_bytes)} B)")
        try:
            parsed = json.loads(raw.decode("utf-8"))
            return ok_json(parsed, status)
        except Exception:
            return ok_json({"ok": status == 200, "target": target, "bytes": len(fw_bytes), "rebooting": True}, status)

    def _forward_ota_request(
        self,
        target: str,
        body_bytes: bytes,
        headers: Dict[str, str],
    ) -> Tuple[int, str, bytes]:
        if self.mode != "esp32":
            return 409, "application/json", json.dumps({
                "ok": False,
                "error": {"code": "SIMULATION_MODE", "message": "Connect a physical ESP32 controller (--mode esp32) to flash OTA firmware."},
            }).encode("utf-8")
        hdr_l = {k.lower(): v for k, v in (headers or {}).items()}
        fw_bytes, form_cam_ip = _parse_multipart_ota(body_bytes, hdr_l.get("content-type", ""))
        return self._forward_firmware_bytes(target, fw_bytes, headers, override_cam_ip=form_cam_ip)

    def _update_ota_job(self, **kwargs: Any) -> Dict[str, Any]:
        with self.lock:
            self.ota_job.update(kwargs)
            return dict(self.ota_job)

    def _run_build_script(self, target: str) -> Tuple[int, str]:
        if self._ota_build_runner is not None:
            return self._ota_build_runner(target)
        cmd = [
            "powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", str(ROOT / "scripts" / "build_firmware.ps1"),
        ]
        if target == "main":
            cmd.append("-BuildMainOnly")
        elif target == "camera":
            cmd.append("-BuildCamOnly")
        try:
            proc = subprocess.run(
                cmd,
                cwd=str(ROOT),
                capture_output=True,
                text=True,
                timeout=300,
                encoding="utf-8",
                errors="replace",
            )
            combined = ((proc.stdout or "") + "\n" + (proc.stderr or "")).strip()
            return proc.returncode, combined
        except subprocess.TimeoutExpired:
            return 1, "Firmware build timed out after 300s."
        except Exception as exc:
            return 1, f"Could not invoke build script: {exc}"

    def _run_build_and_update_worker(
        self,
        target: str,
        cam_ip: str,
        headers: Dict[str, str],
    ) -> None:
        try:
            self._update_ota_job(stage="building", message=f"Compiling {target} firmware...")
            rc, output = self._run_build_script(target)
            tail = "\n".join(output.splitlines()[-18:])[-2000:] if output else ""
            if rc != 0:
                self._update_ota_job(
                    running=False,
                    stage="failed",
                    ok=False,
                    error="Build failed — check compiler log below.",
                    message="Build failed",
                    log_tail=tail,
                    finished_ts=int(time.time()),
                )
                return

            self._update_ota_job(log_tail=tail)
            # Flash ESP32-CAM before Main ESP32 so Main stays online to proxy the camera upload.
            order = ["camera", "main"] if target == "both" else [target]
            results: Dict[str, Any] = {}
            for step in order:
                bin_path = self._ota_main_bin if step == "main" else self._ota_cam_bin
                if not bin_path.is_file():
                    self._update_ota_job(
                        running=False,
                        stage="failed",
                        ok=False,
                        error=f"Compiled binary missing: {bin_path.name}",
                        message="Build output missing",
                        finished_ts=int(time.time()),
                    )
                    return
                label = "Main ESP32" if step == "main" else "ESP32-CAM"
                self._update_ota_job(
                    stage=f"uploading_{step}",
                    message=f"Uploading {label} firmware ({bin_path.stat().st_size:,} B)...",
                )
                fw_bytes = bin_path.read_bytes()
                st, _, raw = self._forward_firmware_bytes(step, fw_bytes, headers, override_cam_ip=cam_ip)
                if st != 200:
                    err_msg = f"{label} OTA failed (HTTP {st})"
                    try:
                        j = json.loads(raw.decode("utf-8"))
                        err_msg = (j.get("error") or {}).get("message") or err_msg
                    except Exception:
                        pass
                    self._update_ota_job(
                        running=False,
                        stage="failed",
                        ok=False,
                        error=err_msg,
                        message=err_msg,
                        results=results,
                        finished_ts=int(time.time()),
                    )
                    return
                results[step] = {"bytes": len(fw_bytes), "rebooting": True}

            msg = (
                "Both ESP32-CAM and Main ESP32 updated; devices rebooting."
                if target == "both"
                else f"{'Main ESP32' if target == 'main' else 'ESP32-CAM'} updated; device rebooting."
            )
            self._update_ota_job(
                running=False,
                stage="done",
                ok=True,
                error="",
                message=msg,
                results=results,
                finished_ts=int(time.time()),
            )
        except Exception as exc:
            self._update_ota_job(
                running=False,
                stage="failed",
                ok=False,
                error=str(exc),
                message=f"Unexpected error: {exc}",
                finished_ts=int(time.time()),
            )

    def _start_build_and_update(
        self,
        body_bytes: bytes,
        headers: Dict[str, str],
    ) -> Tuple[int, str, bytes]:
        def json_resp(obj: Any, status: int = 200) -> Tuple[int, str, bytes]:
            return status, "application/json", json.dumps(obj).encode("utf-8")

        if self.mode != "esp32":
            return json_resp({
                "ok": False,
                "error": {"code": "SIMULATION_MODE", "message": "Connect a physical ESP32 controller (--mode esp32) to build and flash OTA updates."},
            }, 409)
        try:
            payload = json.loads(body_bytes.decode("utf-8")) if body_bytes else {}
        except Exception:
            payload = {}
        target = str(payload.get("target", "both")).strip().lower()
        if target not in ("main", "camera", "both"):
            return json_resp({
                "ok": False,
                "error": {"code": "VALIDATION_ERROR", "message": "target must be 'main', 'camera', or 'both'."},
            }, 400)
        cam_ip = str(payload.get("cam_ip", "") or "").strip()

        with self.lock:
            if self.ota_job.get("running"):
                return json_resp({
                    "ok": False,
                    "error": {"code": "OTA_BUSY", "message": "A build/update job is already running."},
                }, 409)
            job_id = int(self.ota_job.get("id", 0)) + 1
            self.ota_job = {
                "id": job_id,
                "running": True,
                "target": target,
                "stage": "building",
                "message": f"Starting {target} firmware build...",
                "ok": None,
                "error": "",
                "log_tail": "",
                "started_ts": int(time.time()),
                "finished_ts": 0,
                "results": {},
            }
            snapshot = dict(self.ota_job)

        t = threading.Thread(
            target=self._run_build_and_update_worker,
            args=(target, cam_ip, dict(headers or {})),
            daemon=True,
        )
        t.start()
        return json_resp({"ok": True, "job": snapshot}, 202)

    def handle_request(
        self,
        method: str,
        raw_path: str,
        body_bytes: bytes = b"",
        headers: Optional[Dict[str, str]] = None,
    ) -> Tuple[int, str, bytes]:
        parsed = urlparse(raw_path)
        path = parsed.path
        qs = parse_qs(parsed.query)

        if method == "GET" and path == "/api/ota/job":
            with self.lock:
                self.http_requests += 1
                return 200, "application/json", json.dumps({"ok": True, "job": dict(self.ota_job)}).encode("utf-8")

        if method == "POST" and path == "/api/ota/build-and-update":
            with self.lock:
                self.http_requests += 1
            return self._start_build_and_update(body_bytes, headers or {})

        if method == "POST" and path in ("/api/ota/main", "/api/ota/camera"):
            with self.lock:
                self.http_requests += 1
            return self._forward_ota_request(
                "main" if path == "/api/ota/main" else "camera",
                body_bytes,
                headers or {},
            )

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
                    "cv_mode": gemini_vision.get_cv_mode(),
                    "gemini_configured": gemini_vision.is_configured(),
                    "gemini_model": gemini_vision.get_model(),
                    "ollama_enabled": ollama_vision.is_enabled(),
                    "ollama_url": ollama_vision.get_base_url(),
                    "ollama_model": ollama_vision.get_model(),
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
                rec = self.db.get_recognition(rid)
                if not rec:
                    return err_json(404, "NOT_FOUND", "Recognition record not found")
                d = body_json()
                category = d.get("category") or rec.get("predicted_category") or "Unknown"
                target_item_id = (d.get("item_id") or rec.get("predicted_item_id") or "").strip()
                save_reference = d.get("save_reference", True) is not False

                if not self.db.verify_recognition(rid, category, target_item_id or None):
                    return err_json(404, "NOT_FOUND", "Recognition record not found")

                reference_saved = False
                if save_reference and target_item_id and self.db.get_item(target_item_id):
                    cap = self.db.get_capture(rec.get("capture_id", ""))
                    if cap and Path(cap["path"]).is_file():
                        stored = self.db.store_ref_image(target_item_id, Path(cap["path"]).read_bytes())
                        reference_saved = stored is not None

                detail = f"Verified {rid} as {category}"
                if reference_saved:
                    detail += f" — saved local OpenCV/pHash reference for {target_item_id}"
                self.db.append_event("recognition_verified", "user", detail, item_id=target_item_id or None)
                return ok_json({
                    "ok": True,
                    "item_id": target_item_id or None,
                    "reference_saved": reference_saved,
                })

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
            # Poll /jpg frames rather than holding the single-threaded ESP32-CAM /stream loop
            # open (which blocks telemetry heartbeats, /capture, and OTA on the camera).
            try:
                self.send_response(200)
                self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=dargyframe")
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, OSError):
                return

            try:
                while True:
                    t0 = time.monotonic()
                    fast = app._live_stream_mode() == "high_speed"
                    target_interval = (0.03 if fast else 0.08) if app.mode == "esp32" else 0.20
                    try:
                        jpg = app.render_live_frame_jpeg()
                    except Exception as exc:
                        if app._ota_active:
                            time.sleep(0.5)
                            continue
                        base = app.active_cam_stream_base()
                        app._log_cam_error(f"Stream frame failed at {base}/jpg ({type(exc).__name__}: {exc})")
                        time.sleep(0.25 if fast else 0.5)
                        continue
                    hdr = f"--dargyframe\r\nContent-Type: image/jpeg\r\nContent-Length: {len(jpg)}\r\n\r\n".encode("ascii")
                    self.wfile.write(hdr + jpg + b"\r\n")
                    self.wfile.flush()
                    elapsed = time.monotonic() - t0
                    remaining = target_interval - elapsed
                    if remaining > 0:
                        time.sleep(remaining)
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, OSError):
                return

        def _dispatch(self, method: str) -> None:
            raw_path = self.path.split("?")[0]
            if method == "GET" and raw_path == "/api/camera/stream":
                self._stream_mjpeg()
                return
            length = int(self.headers.get("Content-Length", "0") or 0)
            limit = MAX_OTA_REQUEST_BYTES if raw_path in ("/api/ota/main", "/api/ota/camera") else 1024 * 1024
            if length > limit:
                resp = json.dumps({"ok": False, "error": {"code": "PAYLOAD_TOO_LARGE", "message": "Upload exceeds limit"}}).encode("utf-8")
                self.send_response(413)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(resp)))
                self.end_headers()
                self.wfile.write(resp)
                return
            body = self.rfile.read(length) if length > 0 else b""
            hdrs = {k: v for k, v in self.headers.items()}
            status, ctype, resp = app.handle_request(method, self.path, body, hdrs)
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
    if args.mode == "esp32":
        print(f"Bridge target: ESP32={args.esp32_url}  CAM={args.cam_url or '(auto-detect from Main ESP32)'}")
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

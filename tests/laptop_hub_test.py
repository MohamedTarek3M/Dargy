"""Tests for Dargy Hybrid Laptop Hub (SQLite DB, OpenCV vision, REST API, and ESP32 bridge)."""

import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from services.laptop_hub.db import HubDatabase  # noqa: E402
from services.laptop_hub.server import LaptopHubApp  # noqa: E402
from services.laptop_hub import vision  # noqa: E402


def test_laptop_hub_sqlite_vision_and_api(tmp_path):
    db = HubDatabase(tmp_path / "dargy.db", tmp_path / "media")
    app = LaptopHubApp(db, mode="sim", ws_port=8091)

    try:
        # 1. Hub info & dashboard advertise SQLite, stream, and CV honestly
        st, _, raw = app.handle_request("GET", "/api/hub/info")
        info = json.loads(raw)
        assert st == 200 and info["hub_mode"] is True and info["storage_engine"] == "sqlite"
        assert info["stream_available"] is True and info["cv_available"] is True

        st, _, dash_raw = app.handle_request("GET", "/api/dashboard")
        dash = json.loads(dash_raw)
        assert st == 200 and dash["hub_mode"] is True and dash["simulation_mode"] is True
        assert dash["system"]["battery_monitoring_available"] is False

        # 2. Live frame generation & OpenCV contour + annotated JPEG
        jpg = app.render_live_frame_jpeg()
        assert jpg[:2] == b"\xff\xd8" and jpg[-2:] == b"\xff\xd9"
        count, ann = vision.detect_and_annotate_objects(jpg)
        assert count >= 1
        assert ann[:2] == b"\xff\xd8" and ann[-2:] == b"\xff\xd9"

        # 3. Capture & analyze matches seeded reference photo for item-0001
        st, _, analyze_raw = app.handle_request("POST", "/api/hub/analyze", b"{}")
        assert st == 200
        rec = json.loads(analyze_raw)["recognition"]
        assert rec["status"] == "matched"
        assert rec["predicted_item_id"] == "item-0001"
        assert rec["confidence"] >= 0.72
        assert rec["object_count_est"] >= 1

        st, ct, ann_http = app.handle_request("GET", "/api/camera/annotated.jpg")
        assert st == 200 and ct == "image/jpeg" and ann_http[:2] == b"\xff\xd8"

        # 4. CSV exports work from SQLite
        st, ct, inv_csv = app.handle_request("GET", "/api/inventory/export.csv")
        assert st == 200 and "text/csv" in ct and b"M4 Brass Standoffs" in inv_csv
        st, ct, ev_csv = app.handle_request("GET", "/api/events/export.csv")
        assert st == 200 and "text/csv" in ct and b"camera_captured" in ev_csv

        # 5. Simulated weight change reconciles active item quantity & persists in SQLite
        st, _, _ = app.handle_request("POST", "/api/sim/state", json.dumps({"weight_g": 160.0}).encode())
        assert st == 200
        assert db.get_item("item-0001")["quantity"] == 16

        # 6. Backup & restore roundtrip preserves items
        st, _, bk_raw = app.handle_request("GET", "/api/backup")
        bk = json.loads(bk_raw)
        assert st == 200 and bk["schema_version"] == 1
        db.delete_item("item-0002")
        assert db.get_item("item-0002") is None
        st, _, _ = app.handle_request("POST", "/api/restore", bk_raw)
        assert st == 200
        assert db.get_item("item-0002") is not None
    finally:
        db.close()


def test_vision_no_references_is_honest(tmp_path):
    db = HubDatabase(tmp_path / "noref.db", tmp_path / "media")
    app = LaptopHubApp(db, mode="sim", ws_port=8091)
    try:
        jpg = app.render_live_frame_jpeg()
        res = vision.analyze_capture(jpg, [])
        assert res["status"] == "needs_verification"
        assert res["confidence"] == 0.0
        assert res["predicted_item_id"] is None
    finally:
        db.close()


def test_laptop_hub_esp32_mode_disables_sim(tmp_path):
    db = HubDatabase(tmp_path / "bridge.db", tmp_path / "media")
    app = LaptopHubApp(db, mode="esp32", esp32_url="http://192.168.4.1", ws_port=8091)
    try:
        st, _, _ = app.handle_request("POST", "/api/sim/state", b'{"weight_g":50}')
        assert st == 403
        st, _, raw = app.handle_request("GET", "/api/dashboard")
        assert st == 200 and json.loads(raw)["simulation_mode"] is False
    finally:
        db.close()

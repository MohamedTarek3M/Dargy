"""Tests for Dargy Hybrid Laptop Hub (SQLite DB, OpenCV vision, REST API, and ESP32 bridge)."""

import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from services.laptop_hub.db import HubDatabase  # noqa: E402
from services.laptop_hub.server import LaptopHubApp  # noqa: E402
from services.laptop_hub import vision  # noqa: E402
from services import gemini_vision  # noqa: E402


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


def test_gemini_vision_routing_and_fallback(tmp_path, monkeypatch):
    db = HubDatabase(tmp_path / "gem.db", tmp_path / "media")
    app = LaptopHubApp(db, mode="sim", ws_port=8091)
    try:
        jpg = app.render_live_frame_jpeg()
        calls = []

        def fake_gemini_ok(img, items):
            calls.append((len(img), items))
            return {
                "ok": True,
                "item_name": "AA Alkaline Batteries",
                "category": "Batteries",
                "item_id": "",
                "estimated_count": 4,
                "confidence": 0.88,
                "engine": "gemini:gemini-3.8-flash",
                "note": "AA Alkaline Batteries — 4 cylindrical cells visible",
            }

        def fake_gemini_429(img, items):
            return {"ok": False, "error": "Gemini rate limit reached (HTTP 429)"}

        def fake_ollama_ok(img, items):
            return {
                "ok": True,
                "item_name": "Buck Converter Module",
                "category": "Electronics",
                "item_id": "",
                "estimated_count": 1,
                "confidence": 0.78,
                "engine": "ollama:qwen2.5vl:3b",
                "note": "Buck Converter Module — blue PCB with LED display",
            }

        def fake_ollama_down(img, items):
            return {"ok": False, "error": "Ollama unreachable at http://127.0.0.1:11434"}

        # Auto mode with no local references invokes Gemini and stays honest (uncertain because no matching item_id)
        res = vision.analyze_capture(
            jpg, [], known_items=[], gemini_fn=fake_gemini_ok, ollama_fn=fake_ollama_down, cv_mode="auto"
        )
        assert len(calls) == 1
        assert res["engine"] == "gemini:gemini-3.8-flash"
        assert res["predicted_category"] == "Batteries"
        assert res["predicted_item_id"] is None
        assert res["status"] == "uncertain"
        assert res["object_count_est"] == 4

        # Gemini matched to a registered item returns status "matched"
        def fake_gemini_match(img, items):
            return {
                "ok": True,
                "item_name": "M4 Brass Standoffs",
                "category": "Electronics",
                "item_id": "item-0001",
                "estimated_count": 12,
                "confidence": 0.91,
                "engine": "gemini:gemini-3.8-flash",
                "note": "Matches registered standoffs",
            }

        res_match = vision.analyze_capture(
            jpg, [], known_items=[{"id": "item-0001", "name": "M4 Brass Standoffs", "category": "Electronics"}],
            gemini_fn=fake_gemini_match, ollama_fn=fake_ollama_down, cv_mode="gemini"
        )
        assert res_match["status"] == "matched"
        assert res_match["predicted_item_id"] == "item-0001"

        # Rate-limit error on Gemini automatically falls back to local Ollama
        res_ollama_fb = vision.analyze_capture(
            jpg, [], gemini_fn=fake_gemini_429, ollama_fn=fake_ollama_ok, cv_mode="gemini"
        )
        assert res_ollama_fb["engine"] == "ollama:qwen2.5vl:3b"
        assert res_ollama_fb["predicted_category"] == "Electronics"
        assert res_ollama_fb["status"] == "uncertain"
        assert "HTTP 429" in res_ollama_fb["note"]

        # Ollama-only mode skips Gemini completely
        calls.clear()
        res_ollama_only = vision.analyze_capture(
            jpg, [], gemini_fn=fake_gemini_ok, ollama_fn=fake_ollama_ok, cv_mode="ollama"
        )
        assert len(calls) == 0
        assert res_ollama_only["engine"] == "ollama:qwen2.5vl:3b"

        # Both AI tiers failing falls back cleanly to local OpenCV
        res_fb = vision.analyze_capture(
            jpg, [], gemini_fn=fake_gemini_429, ollama_fn=fake_ollama_down, cv_mode="gemini"
        )
        assert res_fb["engine"] == "opencv_contour"
        assert res_fb["status"] == "needs_verification"
        assert "HTTP 429" in res_fb["note"]
        assert "Ollama unreachable" in res_fb["note"]

        # .env loader reads values without overriding existing env vars
        env_file = tmp_path / ".env"
        env_file.write_text('GEMINI_API_KEY="abc123"\nGEMINI_MODEL=gemini-3.5-flash-lite\n', encoding="utf-8")
        monkeypatch.delenv("GEMINI_API_KEY", raising=False)
        monkeypatch.setenv("GEMINI_MODEL", "custom-keep")
        gemini_vision.load_dotenv_if_present(env_file)
        assert gemini_vision.os.environ["GEMINI_API_KEY"] == "abc123"
        assert gemini_vision.os.environ["GEMINI_MODEL"] == "custom-keep"
    finally:
        db.close()


def test_verify_recognition_promotes_reference_for_local_cv(tmp_path):
    db = HubDatabase(tmp_path / "promote.db", tmp_path / "media")
    app = LaptopHubApp(db, mode="sim", ws_port=8091)
    try:
        # Remove seeded reference for item-0002 to simulate a brand-new item
        assert db.get_ref_image_bytes("item-0002") is None

        # Capture a frame and verify it as item-0002 -> auto-saves local reference
        st, _, raw = app.handle_request("POST", "/api/hub/analyze", b"{}")
        assert st == 200
        cap_id = json.loads(raw)["capture_id"]
        rec_id = f"rec-{cap_id}"

        # Opting out of save_reference skips creating the ref image
        st, _, v_skip = app.handle_request(
            "POST",
            f"/api/recognition/{rec_id}/verify",
            json.dumps({"category": "Stationery", "item_id": "item-0002", "save_reference": False}).encode(),
        )
        assert st == 200 and json.loads(v_skip)["reference_saved"] is False
        assert db.get_ref_image_bytes("item-0002") is None

        # Default confirm promotes the confirmed capture to local OpenCV/pHash reference
        st, _, v_ok = app.handle_request(
            "POST",
            f"/api/recognition/{rec_id}/verify",
            json.dumps({"category": "Stationery", "item_id": "item-0002"}).encode(),
        )
        assert st == 200 and json.loads(v_ok)["reference_saved"] is True
        assert db.get_ref_image_bytes("item-0002") is not None

        # Subsequent local-only OpenCV/pHash analysis now recognizes the saved reference offline
        cap_bytes = Path(db.get_capture(cap_id)["path"]).read_bytes()
        refs = [r for r in db.list_reference_files() if r["item_id"] == "item-0002"]
        local_res = vision.analyze_capture(cap_bytes, refs, cv_mode="local")
        assert local_res["status"] == "matched"
        assert local_res["predicted_item_id"] == "item-0002"
        assert local_res["engine"] == "opencv_phash_hsv"
    finally:
        db.close()


def test_laptop_hub_ota_endpoints_and_forwarding(tmp_path):
    from http.server import BaseHTTPRequestHandler, HTTPServer
    import threading

    received = []

    class FakeEsp32Handler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            return

        def do_POST(self):
            ln = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(ln)
            received.append({
                "path": self.path,
                "fw_size": self.headers.get("X-Firmware-Size"),
                "target_ip": self.headers.get("X-Target-IP"),
                "auth": self.headers.get("Authorization"),
                "body": body,
            })
            resp = json.dumps({"ok": True, "rebooting": True}).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(resp)))
            self.end_headers()
            self.wfile.write(resp)

    srv = HTTPServer(("127.0.0.1", 0), FakeEsp32Handler)
    port = srv.server_port
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()

    db_sim = HubDatabase(tmp_path / "ota_sim.db", tmp_path / "media_sim")
    app_sim = LaptopHubApp(db_sim, mode="sim", ws_port=8091)
    db_hw = HubDatabase(tmp_path / "ota_hw.db", tmp_path / "media_hw")
    app_hw = LaptopHubApp(db_hw, mode="esp32", esp32_url=f"http://127.0.0.1:{port}", ws_port=8091)

    try:
        boundary = "----TestOtaBoundary"
        def make_mp(data: bytes, cam_ip: str = ""):
            parts = []
            if cam_ip:
                parts.append(
                    f"--{boundary}\r\nContent-Disposition: form-data; name=\"cam_ip\"\r\n\r\n{cam_ip}\r\n".encode()
                )
            parts.append(
                f"--{boundary}\r\nContent-Disposition: form-data; name=\"firmware\"; filename=\"fw.bin\"\r\n"
                f"Content-Type: application/octet-stream\r\n\r\n".encode() + data + b"\r\n"
            )
            parts.append(f"--{boundary}--\r\n".encode())
            return b"".join(parts), {"Content-Type": f"multipart/form-data; boundary={boundary}"}

        # 1. Simulation mode honestly refuses OTA flashing
        mp_ok, hdr_ok = make_mp(b"\xE9\x04\x02\x20FAKEFW")
        st, _, raw = app_sim.handle_request("POST", "/api/ota/main", mp_ok, hdr_ok)
        assert st == 409 and json.loads(raw)["error"]["code"] == "SIMULATION_MODE"

        # 2. Invalid non-0xE9 firmware binary is rejected before forwarding
        mp_bad, hdr_bad = make_mp(b"not-an-esp32-binary")
        st, _, raw = app_hw.handle_request("POST", "/api/ota/main", mp_bad, hdr_bad)
        assert st == 400 and "0xE9" in json.loads(raw)["error"]["message"]
        assert len(received) == 0

        # 3. Valid Main ESP32 binary forwards with X-Firmware-Size & Authorization
        hdr_auth = dict(hdr_ok, Authorization="Bearer 1234")
        st, _, raw = app_hw.handle_request("POST", "/api/ota/main", mp_ok, hdr_auth)
        assert st == 200 and json.loads(raw)["ok"] is True
        assert received[-1]["path"] == "/api/ota/main"
        assert received[-1]["fw_size"] == str(len(b"\xE9\x04\x02\x20FAKEFW"))
        assert received[-1]["auth"] == "Bearer 1234"
        assert b"\xE9\x04\x02\x20FAKEFW" in received[-1]["body"]

        # 4. Valid ESP32-CAM binary proxies via Main ESP32 with optional X-Target-IP
        mp_cam, hdr_cam = make_mp(b"\xE9\x05\x02\x20CAMFW", cam_ip="172.16.147.13")
        st, _, raw = app_hw.handle_request("POST", "/api/ota/camera", mp_cam, hdr_cam)
        assert st == 200 and json.loads(raw)["ok"] is True
        assert received[-1]["path"] == "/api/ota/camera"
        assert received[-1]["target_ip"] == "172.16.147.13"
        assert received[-1]["fw_size"] == str(len(b"\xE9\x05\x02\x20CAMFW"))

        # 5. Auto build-and-update rejects sim mode honestly
        st, _, raw = app_sim.handle_request("POST", "/api/ota/build-and-update", b'{"target":"both"}')
        assert st == 409 and json.loads(raw)["error"]["code"] == "SIMULATION_MODE"

        # 6. Auto build-and-update builds then flashes CAM first, Main second
        import time
        main_bin = tmp_path / "main.bin"
        cam_bin = tmp_path / "cam.bin"
        main_bin.write_bytes(b"\xE9\x01\x02\x20MAINAUTO")
        cam_bin.write_bytes(b"\xE9\x02\x02\x20CAMAUTO")
        app_hw._ota_main_bin = main_bin
        app_hw._ota_cam_bin = cam_bin
        build_calls = []
        app_hw._ota_build_runner = lambda tgt: (build_calls.append(tgt) or (0, "Build OK"))
        received.clear()

        st, _, raw = app_hw.handle_request(
            "POST",
            "/api/ota/build-and-update",
            json.dumps({"target": "both", "cam_ip": "172.16.147.13"}).encode(),
        )
        assert st == 202 and json.loads(raw)["job"]["running"] is True
        deadline = time.time() + 5.0
        job = {}
        while time.time() < deadline:
            _, _, jraw = app_hw.handle_request("GET", "/api/ota/job")
            job = json.loads(jraw)["job"]
            if not job["running"]:
                break
            time.sleep(0.05)
        assert build_calls == ["both"]
        assert job["stage"] == "done" and job["ok"] is True
        assert [r["path"] for r in received] == ["/api/ota/camera", "/api/ota/main"]

        # 7. Compiler failure stops before uploading anything and exposes log_tail
        received.clear()
        app_hw._ota_build_runner = lambda tgt: (1, "sketch.ino:12: error: expected ';'")
        st, _, _ = app_hw.handle_request("POST", "/api/ota/build-and-update", b'{"target":"main"}')
        assert st == 202
        deadline = time.time() + 5.0
        while time.time() < deadline:
            _, _, jraw = app_hw.handle_request("GET", "/api/ota/job")
            job = json.loads(jraw)["job"]
            if not job["running"]:
                break
            time.sleep(0.05)
        assert job["stage"] == "failed" and job["ok"] is False
        assert "expected ';'" in job["log_tail"]
        assert len(received) == 0
    finally:
        srv.shutdown()
        srv.server_close()
        db_sim.close()
        db_hw.close()

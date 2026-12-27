"""Tests for the Dargy interactive dashboard demo server."""

import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "scripts"))
import demo_dashboard_server as demo  # noqa: E402


def test_demo_server_serves_dashboard_and_full_api():
    b = demo.DemoDargyBackend(ws_port=8091)

    # Static assets served directly from dashboard/src/
    st, ct, html = b.handle_request("GET", "/")
    assert st == 200 and "text/html" in ct and b"Dargy" in html
    st, _, css = b.handle_request("GET", "/app.css")
    assert st == 200 and len(css) > 500
    st, _, js = b.handle_request("GET", "/app.js")
    assert st == 200 and len(js) > 5000

    # Dashboard + honest simulation/battery flags
    st, _, dash_raw = b.handle_request("GET", "/api/dashboard")
    dash = json.loads(dash_raw)
    assert st == 200 and dash["simulation_mode"] is True and dash["source"] == "simulated"
    assert dash["system"]["battery_monitoring_available"] is False
    assert dash["ws_port"] == 8091

    # Simulated camera capture produces valid JPEG
    st, _, cap_raw = b.handle_request("POST", "/api/camera/capture", b"{}")
    assert st == 202
    st, ct, jpg = b.handle_request("GET", "/api/camera/latest.jpg")
    assert st == 200 and ct == "image/jpeg" and jpg[:2] == b"\xff\xd8" and jpg[-2:] == b"\xff\xd9"

    # Simulated drawer open + weight update reconciles active item quantity
    st, _, _ = b.handle_request("POST", "/api/sim/state", json.dumps({"weight_g": 150.0, "drawer_open": True}).encode())
    assert st == 200
    st, _, inv_raw = b.handle_request("GET", "/api/inventory")
    inv = json.loads(inv_raw)
    active = [x for x in inv["items"] if x["id"] == "item-0001"][0]
    assert active["quantity"] == 15

    # Inventory verification & backup/restore
    st, _, _ = b.handle_request("POST", "/api/inventory/item-0004/verify", b'{"quantity":42}')
    assert st == 200
    st, _, bk_raw = b.handle_request("GET", "/api/backup")
    assert st == 200 and json.loads(bk_raw)["schema_version"] == 1

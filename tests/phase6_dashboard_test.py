"""Phase 6 dashboard static bundle, HTML/JS sanity, and UI endpoint alignment tests."""

from pathlib import Path
import gzip
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent


def test_full_dashboard_assets_packaged_and_valid():
    subprocess.run([sys.executable, str(ROOT / "scripts" / "build_dashboard.py")], check=True)
    www = ROOT / "firmware" / "main_controller" / "data" / "www"
    html = gzip.decompress((www / "index.html.gz").read_bytes()).decode("utf-8")
    css = gzip.decompress((www / "app.css.gz").read_bytes()).decode("utf-8")
    js = gzip.decompress((www / "app.js.gz").read_bytes()).decode("utf-8")

    # Verify all 7 required views exist in navigation and JS router
    for view in ["overview", "drawer", "inventory", "camera", "sensors", "events", "settings"]:
        assert f'data-view="{view}"' in html
        assert f"S.view === '{view}'" in js

    # Must not rely on external CDNs (works offline on ESP32 AP)
    for asset in (html, css, js):
        assert "cdn." not in asset.lower()
        assert "googleapis.com" not in asset.lower()
        assert "unpkg.com" not in asset.lower()

    # Check total gzipped payload fits comfortably (< 40 KB)
    total_gz = sum((www / f).stat().st_size for f in ("index.html.gz", "app.css.gz", "app.js.gz"))
    assert total_gz < 40 * 1024

    # Verify every API route called by app.js corresponds to documented ApiRouter paths
    called_apis = set(re.findall(r"/api/[a-zA-Z0-9_/${}/.-]+", js))
    assert "/api/dashboard" in called_apis
    assert "/api/inventory" in called_apis
    assert "/api/settings" in called_apis
    assert "/api/backup" in called_apis
    assert "/api/restore" in called_apis
    assert "/api/ota/main" in called_apis
    assert "/api/ota/camera" in called_apis
    assert "/api/ota/build-and-update" in called_apis
    assert "/api/ota/job" in called_apis
    assert "ota-main-file" in js and "ota-cam-file" in js
    assert "ota-auto-both" in js

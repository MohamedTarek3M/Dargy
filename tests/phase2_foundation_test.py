"""Phase 2 foundation tests: dashboard packaging, LittleFS budget, and C++ unit tests."""

from pathlib import Path
import gzip
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent


def test_dashboard_gzip_bundle_within_esp32_budget():
    script = ROOT / "scripts" / "build_dashboard.py"
    res = subprocess.run([sys.executable, str(script)], capture_output=True, text=True, check=True)
    assert "Total LittleFS web bundle" in res.stdout

    www_dir = ROOT / "firmware" / "main_controller" / "data" / "www"
    expected = ["index.html.gz", "app.css.gz", "app.js.gz"]
    total_size = 0
    for name in expected:
        p = www_dir / name
        assert p.exists(), f"Missing packaged asset {name}"
        raw = gzip.decompress(p.read_bytes())
        assert len(raw) > 50
        total_size += p.stat().st_size

    # Keep phase 2 foundation well under 100 KB compressed
    assert total_size < 100 * 1024


def test_native_cpp_phase2_suite():
    out_exe = ROOT / "tests" / "cpp" / "phase2_core_test.exe"
    src_root = ROOT / "firmware" / "main_controller" / "src"
    cmd = [
        "g++",
        "-std=c++17",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{src_root}",
        str(ROOT / "tests" / "cpp" / "phase2_core_test.cpp"),
        str(src_root / "utils" / "mini_json.cpp"),
        str(src_root / "utils" / "crypto_util.cpp"),
        str(src_root / "config" / "config_manager.cpp"),
        str(src_root / "storage" / "esp_storage.cpp"),
        str(src_root / "storage" / "storage_manager.cpp"),
        str(src_root / "sensors" / "sim_sensors.cpp"),
        str(src_root / "api" / "api_router.cpp"),
        "-o",
        str(out_exe),
    ]
    subprocess.run(cmd, check=True)
    run_res = subprocess.run([str(out_exe)], capture_output=True, text=True, check=True)
    assert "ALL PHASE 2 C++ TESTS PASSED" in run_res.stdout

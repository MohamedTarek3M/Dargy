"""Phase 7 integration tests: native C++ end-to-end cycle, storage stress, and optional CV sidecar."""

from pathlib import Path
import io
import json
import subprocess
from PIL import Image
import pytest

import sys
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "services" / "vision_sidecar"))
import server as cv_server  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


def test_native_cpp_phase7_integration_and_stress():
    out_exe = ROOT / "tests" / "cpp" / "phase7_stress_test.exe"
    src_root = ROOT / "firmware" / "main_controller" / "src"
    cmd = [
        "g++",
        "-std=c++17",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{src_root}",
        str(ROOT / "tests" / "cpp" / "phase7_stress_test.cpp"),
        str(src_root / "utils" / "mini_json.cpp"),
        str(src_root / "utils" / "crypto_util.cpp"),
        str(src_root / "config" / "config_manager.cpp"),
        str(src_root / "storage" / "esp_storage.cpp"),
        str(src_root / "storage" / "storage_manager.cpp"),
        str(src_root / "sensors" / "sim_sensors.cpp"),
        str(src_root / "sensors" / "lighting_controller.cpp"),
        str(src_root / "inventory" / "inventory_engine.cpp"),
        str(src_root / "api" / "api_router.cpp"),
        "-o",
        str(out_exe),
    ]
    subprocess.run(cmd, check=True)
    run_res = subprocess.run([str(out_exe)], capture_output=True, text=True, check=True)
    assert "ALL PHASE 7 C++ INTEGRATION & STRESS TESTS PASSED" in run_res.stdout


def test_optional_cv_sidecar_matching(tmp_path):
    ref_dir = tmp_path / "refs"
    ref_dir.mkdir()
    img = Image.new("RGB", (128, 128), color=(30, 144, 255))
    buf = io.BytesIO()
    img.save(buf, format="JPEG")
    jpg = buf.getvalue()
    (ref_dir / "item-0001.jpg").write_bytes(jpg)
    (ref_dir / "metadata.json").write_text(json.dumps({"item-0001": {"category": "Tools"}}), encoding="utf-8")

    lib = cv_server.ReferenceLibrary(ref_dir)
    assert len(lib.refs) == 1

    body = lib.match_jpeg(jpg)
    assert body["item_id"] == "item-0001"
    assert body["category"] == "Tools"
    assert body["confidence"] >= 0.9

    with pytest.raises(Exception):
        lib.match_jpeg(b"not-a-jpeg")

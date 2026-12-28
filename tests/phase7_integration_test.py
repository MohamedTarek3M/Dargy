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

    # Sidecar uses Gemini fallback when pHash has no references
    empty_lib = cv_server.ReferenceLibrary(tmp_path / "empty_refs")
    gem_res = empty_lib.match_jpeg(
        jpg,
        gemini_fn=lambda _img, _items: {
            "ok": True,
            "item_name": "USB-C Cable",
            "category": "Cables",
            "item_id": "",
            "estimated_count": 2,
            "confidence": 0.85,
            "engine": "gemini:gemini-3.8-flash",
            "note": "USB-C Cable — coiled black cable",
        },
        cv_mode="auto",
    )
    assert gem_res["category"] == "Cables"
    assert gem_res["engine"] == "gemini:gemini-3.8-flash"

    # Sidecar falls back from Gemini 429 -> Ollama before local pHash
    ol_res = empty_lib.match_jpeg(
        jpg,
        gemini_fn=lambda _img, _items: {"ok": False, "error": "Gemini rate limit reached (HTTP 429)"},
        ollama_fn=lambda _img, _items: {
            "ok": True,
            "item_name": "USB-C Cable",
            "category": "Cables",
            "item_id": "",
            "estimated_count": 1,
            "confidence": 0.77,
            "engine": "ollama:qwen2.5vl:3b",
            "note": "USB-C Cable — black cable",
        },
        cv_mode="auto",
    )
    assert ol_res["engine"] == "ollama:qwen2.5vl:3b"
    assert ol_res["category"] == "Cables"
    assert "HTTP 429" in ol_res["note"]

    # Sidecar falls back to local pHash cleanly when both AI tiers fail
    fb_res = empty_lib.match_jpeg(
        jpg,
        gemini_fn=lambda _img, _items: {"ok": False, "error": "Gemini rate limit reached (HTTP 429)"},
        ollama_fn=lambda _img, _items: {"ok": False, "error": "Ollama unreachable"},
        cv_mode="auto",
    )
    assert fb_res["engine"] == "phash"
    assert "HTTP 429" in fb_res["note"]
    assert "Ollama unreachable" in fb_res["note"]

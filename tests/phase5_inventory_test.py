"""Phase 5 inventory estimation, mixed-item safety, FSM workflow, and recognition tests."""

from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parent.parent


def test_native_cpp_phase5_inventory():
    out_exe = ROOT / "tests" / "cpp" / "phase5_inventory_test.exe"
    src_root = ROOT / "firmware" / "main_controller" / "src"
    cmd = [
        "g++",
        "-std=c++17",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{src_root}",
        str(ROOT / "tests" / "cpp" / "phase5_inventory_test.cpp"),
        str(src_root / "utils" / "mini_json.cpp"),
        str(src_root / "utils" / "crypto_util.cpp"),
        str(src_root / "config" / "config_manager.cpp"),
        str(src_root / "storage" / "esp_storage.cpp"),
        str(src_root / "storage" / "storage_manager.cpp"),
        str(src_root / "inventory" / "inventory_engine.cpp"),
        "-o",
        str(out_exe),
    ]
    subprocess.run(cmd, check=True)
    run_res = subprocess.run([str(out_exe)], capture_output=True, text=True, check=True)
    assert "ALL PHASE 5 C++ INVENTORY TESTS PASSED" in run_res.stdout

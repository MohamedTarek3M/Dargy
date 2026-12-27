"""Phase 3 sensor, filtering, calibration, debounce, and lighting test runner."""

from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parent.parent


def test_native_cpp_phase3_sensors():
    out_exe = ROOT / "tests" / "cpp" / "phase3_sensors_test.exe"
    src_root = ROOT / "firmware" / "main_controller" / "src"
    cmd = [
        "g++",
        "-std=c++11",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{src_root}",
        str(ROOT / "tests" / "cpp" / "phase3_sensors_test.cpp"),
        str(src_root / "sensors" / "weight_processor.cpp"),
        str(src_root / "sensors" / "lighting_controller.cpp"),
        "-o",
        str(out_exe),
    ]
    subprocess.run(cmd, check=True)
    run_res = subprocess.run([str(out_exe)], capture_output=True, text=True, check=True)
    assert "ALL PHASE 3 C++ SENSOR TESTS PASSED" in run_res.stdout

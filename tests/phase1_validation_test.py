"""Phase 1 hardware, GPIO, and partition validation tests."""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent.parent


def test_partition_table_valid_4mb_layout():
    part_file = ROOT / "firmware" / "main_controller" / "partitions.csv"
    assert part_file.exists()

    rows = []
    for raw_line in part_file.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        parts = [p.strip() for p in line.split(",")]
        assert len(parts) >= 5, f"Malformed partition row: {line}"
        name, ptype, subtype, offset_s, size_s = parts[:5]
        offset = int(offset_s, 16)
        size = int(size_s, 16)
        rows.append((name, ptype, subtype, offset, size))

    # Ensure strictly ascending non-overlapping layout within 4 MB (0x400000)
    prev_end = 0x9000
    ota_sizes = []
    for name, ptype, subtype, offset, size in rows:
        assert offset >= prev_end, f"Overlap before {name}"
        assert size > 0, f"Zero size for {name}"
        if ptype == "app":
            assert offset % 0x10000 == 0, f"App partition {name} must be 64KB aligned"
            ota_sizes.append(size)
        prev_end = offset + size

    assert prev_end <= 0x400000, f"Partitions exceed 4MB flash: {hex(prev_end)}"
    assert len(ota_sizes) == 2 and ota_sizes[0] == ota_sizes[1]


def test_main_gpio_assignments_unique_and_safe():
    cfg = (ROOT / "firmware" / "main_controller" / "src" / "config" / "board_config.h").read_text(encoding="utf-8")
    pin_matches = re.findall(r"constexpr\s+int8_t\s+([A-Z0-9_]+)\s*=\s*(-?\d+);", cfg)
    assert len(pin_matches) >= 11

    active_pins = {name: int(val) for name, val in pin_matches if not name.startswith("RESERVED_")}
    reserved_pins = {name: int(val) for name, val in pin_matches if name.startswith("RESERVED_")}

    # All active pins must be unique
    vals = list(active_pins.values())
    assert len(vals) == len(set(vals)), f"Duplicate active GPIOs: {active_pins}"

    # No active pin may touch reserved bus pins, flash (6..11), UART0 (1,3), or risky strapping (0,2,12,15)
    forbidden = {0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 12, 15} | set(reserved_pins.values())
    for name, gpio in active_pins.items():
        assert gpio not in forbidden, f"{name} uses forbidden/reserved GPIO {gpio}"

    # Input-only GPIOs (34..39) must not be assigned to output functions
    input_only = {34, 35, 36, 39}
    output_names = {"TFT_SCK", "TFT_MOSI", "TFT_CS", "TFT_DC", "TFT_RST", "TFT_BLK", "HX711_SCK", "LED_MOSFET_1", "LED_MOSFET_2"}
    for name in output_names:
        assert active_pins[name] not in input_only, f"Output {name} mapped to input-only GPIO"

    # Baseline BOM has no battery monitoring hardware
    assert "DARGY_HAS_BATTERY_MONITOR 0" in cfg


def test_required_phase1_docs_exist():
    docs = [
        "README.md",
        "documentation/architecture.md",
        "documentation/hardware_connections.md",
        "documentation/storage.md",
        "documentation/api.md",
        "documentation/networking.md",
        "documentation/calibration.md",
    ]
    for rel in docs:
        path = ROOT / rel
        assert path.exists() and path.stat().st_size > 400, f"Missing or incomplete doc: {rel}"

"""Package static dashboard assets into gzipped files for ESP32 LittleFS."""

from pathlib import Path
import gzip
import shutil

ROOT = Path(__file__).resolve().parent.parent
SRC_DIR = ROOT / "dashboard" / "src"
OUT_DIR = ROOT / "firmware" / "main_controller" / "data" / "www"


def build_dashboard() -> dict[str, tuple[int, int]]:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for existing in OUT_DIR.glob("*"):
        if existing.is_file():
            existing.unlink()

    stats: dict[str, tuple[int, int]] = {}
    for src_file in sorted(SRC_DIR.iterdir()):
        if not src_file.is_file():
            continue
        raw = src_file.read_bytes()
        gz_path = OUT_DIR / f"{src_file.name}.gz"
        compressed = gzip.compress(raw, compresslevel=9, mtime=0)
        gz_path.write_bytes(compressed)
        stats[gz_path.name] = (len(raw), len(compressed))
    return stats


if __name__ == "__main__":
    results = build_dashboard()
    total_gz = sum(v[1] for v in results.values())
    for name, (raw_sz, gz_sz) in results.items():
        print(f"  {name}: {raw_sz} B -> {gz_sz} B")
    print(f"Total LittleFS web bundle: {total_gz} B ({total_gz / 1024:.2f} KB)")

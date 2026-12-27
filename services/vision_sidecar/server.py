"""Optional Dargy External Computer Vision Sidecar Service.

Strictly optional: Main ESP32 and dashboard operate completely without it.
Uses OpenCV / Pillow / ImageHash (when reference images are provided) to assist
category/item matching on a local PC or LAN host when enabled in Settings.
"""

from __future__ import annotations

from http.server import BaseHTTPRequestHandler, HTTPServer
import io
import json
from pathlib import Path
from typing import Dict, Tuple

from PIL import Image
import imagehash


class ReferenceLibrary:
    def __init__(self, ref_dir: Path):
        self.ref_dir = ref_dir
        self.refs: Dict[str, Tuple[str, imagehash.ImageHash]] = {}
        self.reload()

    def reload(self) -> None:
        self.refs.clear()
        if not self.ref_dir.exists():
            return
        meta_path = self.ref_dir / "metadata.json"
        meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.exists() else {}
        for img_path in self.ref_dir.glob("*.jpg"):
            item_id = img_path.stem
            cat = meta.get(item_id, {}).get("category", "Miscellaneous")
            with Image.open(img_path) as im:
                h = imagehash.phash(im.convert("RGB"))
            self.refs[item_id] = (cat, h)

    def match_jpeg(self, jpeg_bytes: bytes) -> dict:
        with Image.open(io.BytesIO(jpeg_bytes)) as im:
            rgb = im.convert("RGB")
            query_hash = imagehash.phash(rgb)
            w, h = rgb.size

        if not self.refs:
            return {
                "ok": True,
                "category": "Unknown",
                "item_id": "",
                "confidence": 0.0,
                "note": f"No reference images loaded ({w}x{h} JPEG analyzed)",
            }

        best_id = ""
        best_cat = "Unknown"
        best_dist = 64
        for item_id, (cat, ref_hash) in self.refs.items():
            dist = int(query_hash - ref_hash)
            if dist < best_dist:
                best_dist = dist
                best_id = item_id
                best_cat = cat

        conf = max(0.0, min(1.0, 1.0 - (best_dist / 32.0)))
        if conf < 0.45:
            return {
                "ok": True,
                "category": "Unknown",
                "item_id": "",
                "confidence": round(conf, 2),
                "note": "Low perceptual match confidence; verify manually",
            }
        return {
            "ok": True,
            "category": best_cat,
            "item_id": best_id,
            "confidence": round(conf, 2),
            "note": f"Matched reference {best_id} (pHash distance={best_dist})",
        }


def make_handler(lib: ReferenceLibrary):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format: str, *args) -> None:
            return

        def do_GET(self):
            if self.path == "/health":
                body = json.dumps({"ok": True, "references": len(lib.refs)}).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            self.send_error(404)

        def do_POST(self):
            if self.path != "/recognize":
                self.send_error(404)
                return
            length = int(self.headers.get("Content-Length", "0"))
            if length <= 0 or length > 512 * 1024:
                self.send_error(400, "Invalid JPEG payload size")
                return
            raw = self.rfile.read(length)
            try:
                result = lib.match_jpeg(raw)
            except Exception as exc:
                body = json.dumps({"ok": False, "error": str(exc)}).encode("utf-8")
                self.send_response(400)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(body)
                return

            body = json.dumps(result).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    return Handler


def main() -> None:
    ref_dir = Path(__file__).resolve().parent / "references"
    ref_dir.mkdir(parents=True, exist_ok=True)
    lib = ReferenceLibrary(ref_dir)
    srv = HTTPServer(("0.0.0.0", 5055), make_handler(lib))
    print(f"Dargy optional CV sidecar listening on :5055 ({len(lib.refs)} references)")
    srv.serve_forever()


if __name__ == "__main__":
    main()

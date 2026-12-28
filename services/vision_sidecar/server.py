"""Optional Dargy External Computer Vision Sidecar Service.

Strictly optional: Main ESP32 and dashboard operate completely without it.
Combines a 3-tier recognition pipeline with zero training data required:
1. Local perceptual hashing (`ImageHash` + `Pillow`) against saved references.
2. Zero-shot **Gemini Flash** (when `GEMINI_API_KEY` is configured in `.env`).
3. Local **Ollama** vision fallback (default: `qwen2.5vl:3b` at `127.0.0.1:11434`).
Falls back cleanly to local pHash if both AI backends are offline or unavailable.
"""

from __future__ import annotations

from http.server import BaseHTTPRequestHandler, HTTPServer
import io
import json
from pathlib import Path
import sys
from typing import Callable, Dict, List, Optional, Tuple

from PIL import Image
import imagehash

ROOT = Path(__file__).resolve().parent.parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from services import gemini_vision, ollama_vision  # noqa: E402


class ReferenceLibrary:
    def __init__(self, ref_dir: Path):
        self.ref_dir = ref_dir
        self.refs: Dict[str, Tuple[str, imagehash.ImageHash]] = {}
        self.meta: Dict[str, dict] = {}
        self.reload()

    def reload(self) -> None:
        self.refs.clear()
        self.meta.clear()
        if not self.ref_dir.exists():
            return
        meta_path = self.ref_dir / "metadata.json"
        self.meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.exists() else {}
        for img_path in self.ref_dir.glob("*.jpg"):
            item_id = img_path.stem
            cat = self.meta.get(item_id, {}).get("category", "Miscellaneous")
            with Image.open(img_path) as im:
                h = imagehash.phash(im.convert("RGB"))
            self.refs[item_id] = (cat, h)

    def known_items(self) -> List[Dict[str, str]]:
        out: List[Dict[str, str]] = []
        for item_id, (cat, _) in self.refs.items():
            entry = self.meta.get(item_id, {})
            out.append({
                "id": item_id,
                "name": str(entry.get("name") or item_id),
                "category": str(cat),
            })
        return out

    def _try_ai_backends(
        self,
        mode: str,
        jpeg_bytes: bytes,
        known: List[Dict[str, str]],
        gemini_fn: Optional[Callable[[bytes, Optional[List[Dict[str, str]]]], dict]],
        ollama_fn: Optional[Callable[[bytes, Optional[List[Dict[str, str]]]], dict]],
    ) -> Tuple[Optional[dict], List[str]]:
        errors: List[str] = []
        use_gemini = mode in ("auto", "gemini") and (
            gemini_fn is not None or gemini_vision.is_configured()
        )
        use_ollama = mode in ("auto", "gemini", "ollama") and (
            ollama_fn is not None or ollama_vision.is_enabled()
        )

        if use_gemini:
            call_gemini = gemini_fn or (
                lambda img, items: gemini_vision.identify_drawer_jpeg(img, known_items=items)
            )
            g_res = call_gemini(jpeg_bytes, known)
            if g_res.get("ok"):
                return g_res, errors
            errors.append(str(g_res.get("error") or "Gemini unavailable"))

        if use_ollama:
            call_ollama = ollama_fn or (
                lambda img, items: ollama_vision.identify_drawer_jpeg(img, known_items=items)
            )
            o_res = call_ollama(jpeg_bytes, known)
            if o_res.get("ok"):
                return o_res, errors
            errors.append(str(o_res.get("error") or "Ollama unavailable"))

        return None, errors

    def match_jpeg(
        self,
        jpeg_bytes: bytes,
        gemini_fn: Optional[Callable[[bytes, Optional[List[Dict[str, str]]]], dict]] = None,
        cv_mode: Optional[str] = None,
        ollama_fn: Optional[Callable[[bytes, Optional[List[Dict[str, str]]]], dict]] = None,
    ) -> dict:
        with Image.open(io.BytesIO(jpeg_bytes)) as im:
            rgb = im.convert("RGB")
            query_hash = imagehash.phash(rgb)
            w, h = rgb.size

        mode = (cv_mode or gemini_vision.get_cv_mode()).strip().lower()
        known = self.known_items()
        fallback_errors: List[str] = []

        if mode in ("gemini", "ollama"):
            ai_res, errs = self._try_ai_backends(mode, jpeg_bytes, known, gemini_fn, ollama_fn)
            if ai_res is not None:
                if errs:
                    ai_res = dict(ai_res)
                    ai_res["note"] = f"{ai_res.get('note', '')} [Fallback: {'; '.join(errs)}]".strip()
                return ai_res
            fallback_errors.extend(errs)

        if not self.refs:
            local = {
                "ok": True,
                "category": "Unknown",
                "item_id": "",
                "confidence": 0.0,
                "engine": "phash",
                "note": f"No reference images loaded ({w}x{h} JPEG analyzed)",
            }
        else:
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
                local = {
                    "ok": True,
                    "category": "Unknown",
                    "item_id": "",
                    "confidence": round(conf, 2),
                    "engine": "phash",
                    "note": "Low perceptual match confidence; verify manually",
                }
            else:
                local = {
                    "ok": True,
                    "category": best_cat,
                    "item_id": best_id,
                    "confidence": round(conf, 2),
                    "engine": "phash",
                    "note": f"Matched reference {best_id} (pHash distance={best_dist})",
                }

        if mode == "auto" and (local["confidence"] < 0.72 or not local["item_id"]):
            ai_res, errs = self._try_ai_backends(mode, jpeg_bytes, known, gemini_fn, ollama_fn)
            if ai_res is not None:
                if errs:
                    ai_res = dict(ai_res)
                    ai_res["note"] = f"{ai_res.get('note', '')} [Fallback: {'; '.join(errs)}]".strip()
                return ai_res
            fallback_errors.extend(errs)

        if fallback_errors:
            local["note"] = f"{local['note']} [Fallback: {'; '.join(fallback_errors)}]"
        return local


def make_handler(lib: ReferenceLibrary):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format: str, *args) -> None:
            return

        def do_GET(self):
            if self.path == "/health":
                body = json.dumps({
                    "ok": True,
                    "references": len(lib.refs),
                    "cv_mode": gemini_vision.get_cv_mode(),
                    "gemini_configured": gemini_vision.is_configured(),
                    "gemini_model": gemini_vision.get_model(),
                    "ollama_enabled": ollama_vision.is_enabled(),
                    "ollama_url": ollama_vision.get_base_url(),
                    "ollama_model": ollama_vision.get_model(),
                }).encode("utf-8")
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
    gemini_status = (
        f"enabled ({gemini_vision.get_model()})"
        if gemini_vision.is_configured()
        else "disabled (set GEMINI_API_KEY in .env to enable)"
    )
    ollama_status = (
        f"enabled ({ollama_vision.get_model()} @ {ollama_vision.get_base_url()})"
        if ollama_vision.is_enabled()
        else "disabled"
    )
    print(
        f"Dargy optional CV sidecar listening on :5055 "
        f"({len(lib.refs)} references, mode={gemini_vision.get_cv_mode()}, "
        f"Gemini: {gemini_status}, Ollama: {ollama_status})"
    )
    srv.serve_forever()


if __name__ == "__main__":
    main()

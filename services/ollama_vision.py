"""Zero-dependency Ollama local vision client for Dargy.

Uses Python's standard library (urllib + json + base64) to call a local Ollama
server (default: http://127.0.0.1:11434) running a vision model such as
`qwen2.5vl:3b`. Reuses `.env` loading, prompt building, and JSON parsing from
`services.gemini_vision` so both AI backends share the exact same contract.

Environment variables:
  OLLAMA_ENABLED   - "true"/"1" (default) or "false"/"0" to disable
  OLLAMA_URL       - Ollama base URL (default: http://127.0.0.1:11434)
  OLLAMA_MODEL     - Local vision model tag (default: qwen2.5vl:3b)
  OLLAMA_TIMEOUT_S - Request timeout in seconds (default: 120)
"""

from __future__ import annotations

import base64
import json
import os
from typing import Any, Dict, List, Optional
import urllib.error
import urllib.request

from services import gemini_vision

DEFAULT_URL = "http://127.0.0.1:11434"
DEFAULT_MODEL = "qwen2.5vl:3b"
DEFAULT_TIMEOUT_S = 120.0

RESPONSE_SCHEMA: Dict[str, Any] = {
    "type": "object",
    "properties": {
        "item_name": {"type": "string"},
        "category": {"type": "string"},
        "matched_item_id": {"type": "string"},
        "estimated_count": {"type": "integer"},
        "estimated_unit_weight_g": {"type": "number"},
        "estimated_total_weight_g": {"type": "number"},
        "confidence": {"type": "number"},
        "note": {"type": "string"},
    },
    "required": [
        "item_name",
        "category",
        "matched_item_id",
        "estimated_count",
        "estimated_unit_weight_g",
        "estimated_total_weight_g",
        "confidence",
        "note",
    ],
}


def get_base_url() -> str:
    gemini_vision.load_dotenv_if_present()
    raw = os.environ.get("OLLAMA_URL", DEFAULT_URL).strip() or DEFAULT_URL
    return raw.rstrip("/")


def get_model() -> str:
    gemini_vision.load_dotenv_if_present()
    return os.environ.get("OLLAMA_MODEL", DEFAULT_MODEL).strip() or DEFAULT_MODEL


def get_timeout_s() -> float:
    gemini_vision.load_dotenv_if_present()
    raw = os.environ.get("OLLAMA_TIMEOUT_S", str(DEFAULT_TIMEOUT_S)).strip()
    try:
        return max(3.0, float(raw))
    except ValueError:
        return DEFAULT_TIMEOUT_S


def is_enabled() -> bool:
    gemini_vision.load_dotenv_if_present()
    flag = os.environ.get("OLLAMA_ENABLED", "true").strip().lower()
    if flag in ("0", "false", "no", "off"):
        return False
    return gemini_vision.get_cv_mode() != "local"


def identify_drawer_jpeg(
    jpeg_bytes: bytes,
    known_items: Optional[List[Dict[str, str]]] = None,
    timeout_s: Optional[float] = None,
    base_url: Optional[str] = None,
    model: Optional[str] = None,
) -> Dict[str, Any]:
    """Send one drawer JPEG to local Ollama `/api/generate` and return a normalized dict.

    Matches the exact return shape of `gemini_vision.identify_drawer_jpeg`:
      ok, item_name, category, item_id, estimated_count, confidence, engine, note
    On any failure (disabled, Ollama not running, model missing, timeout, bad JSON),
    returns ok=False with an informative `error` string for clean fallback.
    """
    gemini_vision.load_dotenv_if_present()
    if not jpeg_bytes or jpeg_bytes[:2] != b"\xff\xd8":
        return {"ok": False, "error": "Invalid JPEG bytes"}

    chosen_url = (base_url or get_base_url()).rstrip("/")
    chosen_model = (model or get_model()).strip() or DEFAULT_MODEL
    chosen_timeout = float(timeout_s if timeout_s is not None else get_timeout_s())
    engine_name = f"ollama:{chosen_model}"

    body = {
        "model": chosen_model,
        "prompt": gemini_vision._build_prompt(known_items),
        "images": [base64.b64encode(jpeg_bytes).decode("ascii")],
        "stream": False,
        "format": RESPONSE_SCHEMA,
        "options": {"temperature": 0.1},
    }

    req = urllib.request.Request(
        f"{chosen_url}/api/generate",
        data=json.dumps(body).encode("utf-8"),
        headers={"Content-Type": "application/json"},
        method="POST",
    )

    try:
        with urllib.request.urlopen(req, timeout=chosen_timeout) as resp:
            payload = json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            return {"ok": False, "error": f"Ollama model '{chosen_model}' not found (run: ollama pull {chosen_model})"}
        return {"ok": False, "error": f"Ollama HTTP error {exc.code}"}
    except urllib.error.URLError:
        return {"ok": False, "error": f"Ollama unreachable at {chosen_url}"}
    except Exception as exc:
        return {"ok": False, "error": f"Ollama request failed: {exc}"}

    raw_text = str(payload.get("response") or "").strip()
    if not raw_text:
        return {"ok": False, "error": "Ollama returned empty response"}

    try:
        parsed = gemini_vision._parse_model_json(raw_text)
    except Exception as exc:
        return {"ok": False, "error": f"Ollama response parse error: {exc}"}

    valid_ids = {str(it.get("id", "")).strip() for it in (known_items or []) if it.get("id")}
    raw_item_id = str(parsed.get("matched_item_id") or "").strip()
    matched_id = raw_item_id if (raw_item_id and raw_item_id in valid_ids) else ""

    item_name = str(parsed.get("item_name") or "Unknown item").strip()
    category = str(parsed.get("category") or "Unknown").strip()
    try:
        est_count = max(0, int(parsed.get("estimated_count") or 0))
    except (TypeError, ValueError):
        est_count = 0
    try:
        est_unit_g = round(max(0.0, float(parsed.get("estimated_unit_weight_g") or 0.0)), 2)
    except (TypeError, ValueError):
        est_unit_g = 0.0
    try:
        est_total_g = round(max(0.0, float(parsed.get("estimated_total_weight_g") or 0.0)), 2)
    except (TypeError, ValueError):
        est_total_g = 0.0
    if est_total_g == 0.0 and est_unit_g > 0.0 and est_count > 0:
        est_total_g = round(est_unit_g * est_count, 2)
    try:
        conf = round(max(0.0, min(1.0, float(parsed.get("confidence") or 0.0))), 2)
    except (TypeError, ValueError):
        conf = 0.0
    note = str(parsed.get("note") or "").strip()
    if item_name and item_name.lower() not in note.lower():
        note = f"{item_name} — {note}" if note else item_name

    return {
        "ok": True,
        "item_name": item_name,
        "category": category,
        "item_id": matched_id,
        "estimated_count": est_count,
        "estimated_unit_weight_g": est_unit_g,
        "estimated_total_weight_g": est_total_g,
        "confidence": conf,
        "engine": engine_name,
        "note": note,
    }

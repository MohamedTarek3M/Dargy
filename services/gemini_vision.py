"""Zero-dependency Gemini Flash vision client for Dargy.

Uses Python's standard library (urllib + json + base64) so no extra SDK package
is required. Reads configuration from environment variables or a local `.env`
file at the repository root (never overriding already-set environment variables).

Environment variables:
  GEMINI_API_KEY  - Google AI Studio API key (leave empty to stay offline/local)
  GEMINI_MODEL    - Gemini model ID (default: gemini-3.8-flash)
  DARGY_CV_MODE   - "auto" (local OpenCV/pHash -> Gemini -> Ollama -> local),
                    "gemini" (Gemini -> Ollama -> local),
                    "ollama" (Ollama -> local, 100% offline local AI),
                    or "local" (offline OpenCV/pHash only)
"""

from __future__ import annotations

import base64
import json
import os
from pathlib import Path
from typing import Any, Dict, List, Optional
import urllib.error
import urllib.parse
import urllib.request

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_MODEL = "gemini-3.8-flash"
VALID_CV_MODES = ("auto", "gemini", "ollama", "local")
API_BASE = "https://generativelanguage.googleapis.com/v1beta/models"

_ENV_LOADED = False


def load_dotenv_if_present(env_path: Optional[Path] = None) -> None:
    """Load simple KEY=VALUE pairs from `.env` without clobbering existing env vars."""
    global _ENV_LOADED
    if _ENV_LOADED and env_path is None:
        return
    path = env_path or (ROOT / ".env")
    if env_path is None:
        _ENV_LOADED = True
    if not path.is_file():
        return
    try:
        for raw_line in path.read_text(encoding="utf-8").splitlines():
            line = raw_line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, val = line.split("=", 1)
            key = key.strip()
            val = val.strip()
            if len(val) >= 2 and val[0] == val[-1] and val[0] in ("'", '"'):
                val = val[1:-1]
            if key and key not in os.environ:
                os.environ[key] = val
    except OSError:
        pass


def get_api_key() -> str:
    load_dotenv_if_present()
    return os.environ.get("GEMINI_API_KEY", "").strip()


def get_model() -> str:
    load_dotenv_if_present()
    return os.environ.get("GEMINI_MODEL", DEFAULT_MODEL).strip() or DEFAULT_MODEL


def get_cv_mode() -> str:
    load_dotenv_if_present()
    mode = os.environ.get("DARGY_CV_MODE", "auto").strip().lower()
    return mode if mode in VALID_CV_MODES else "auto"


def is_configured() -> bool:
    return bool(get_api_key()) and get_cv_mode() != "local"


def _build_prompt(known_items: Optional[List[Dict[str, str]]] = None) -> str:
    lines = [
        "You are inspecting a top-down camera snapshot inside a smart storage drawer.",
        "Identify the main item(s) visible in the drawer honestly and concisely.",
        "If the drawer looks empty, set category to 'Empty', item_name to 'Empty drawer', estimated_count to 0, estimated_unit_weight_g to 0, and estimated_total_weight_g to 0.",
        "Estimate how many of the main item are visible (estimated_count), the typical weight in grams of ONE unit (estimated_unit_weight_g), and the total visible weight in grams (estimated_total_weight_g). Use 0 if impossible to estimate.",
        "If unsure between very similar small parts (e.g., M4 vs M5 screws), lower your confidence score honestly.",
    ]
    if known_items:
        lines.append("Known registered items in this storage system (match exact ID only if clearly the same item):")
        for it in known_items[:40]:
            item_id = str(it.get("id", "")).strip()
            name = str(it.get("name", "")).strip()
            cat = str(it.get("category", "")).strip()
            if item_id and name:
                lines.append(f"- id={item_id} | name={name} | category={cat}")
        lines.append("If the visible item does not match any registered item, set matched_item_id to an empty string.")
    else:
        lines.append("No registered items were provided; set matched_item_id to an empty string.")
    return "\n".join(lines)


def _extract_response_text(payload: Dict[str, Any]) -> str:
    candidates = payload.get("candidates") or []
    if not candidates:
        raise ValueError("Gemini returned no candidates")
    parts = (candidates[0].get("content") or {}).get("parts") or []
    texts = [str(p["text"]) for p in parts if isinstance(p, dict) and p.get("text")]
    if not texts:
        raise ValueError("Gemini returned empty response text")
    return "\n".join(texts).strip()


def _parse_model_json(raw_text: str) -> Dict[str, Any]:
    cleaned = raw_text.strip()
    if cleaned.startswith("```"):
        lines = cleaned.splitlines()
        if lines and lines[0].startswith("```"):
            lines = lines[1:]
        if lines and lines[-1].strip() == "```":
            lines = lines[:-1]
        cleaned = "\n".join(lines).strip()
    data = json.loads(cleaned)
    if not isinstance(data, dict):
        raise ValueError("Gemini JSON output was not an object")
    return data


def identify_drawer_jpeg(
    jpeg_bytes: bytes,
    known_items: Optional[List[Dict[str, str]]] = None,
    timeout_s: float = 15.0,
    api_key: Optional[str] = None,
    model: Optional[str] = None,
) -> Dict[str, Any]:
    """Send one drawer JPEG to Gemini Flash and return a normalized result dict.

    Returns a dict with:
      ok, item_name, category, item_id, estimated_count, confidence, engine, note
    On any failure (missing key, HTTP 429, timeout, parse error), returns ok=False
    with an informative `error` string so callers can fall back to local CV cleanly.
    """
    load_dotenv_if_present()
    key = (api_key if api_key is not None else os.environ.get("GEMINI_API_KEY", "")).strip()
    if not key:
        return {"ok": False, "error": "GEMINI_API_KEY is not configured"}
    if not jpeg_bytes or jpeg_bytes[:2] != b"\xff\xd8":
        return {"ok": False, "error": "Invalid JPEG bytes"}

    chosen_model = (model or get_model()).strip() or DEFAULT_MODEL
    engine_name = f"gemini:{chosen_model}"
    url = f"{API_BASE}/{urllib.parse.quote(chosen_model, safe='-_.')}:generateContent"

    body = {
        "contents": [
            {
                "parts": [
                    {
                        "inline_data": {
                            "mime_type": "image/jpeg",
                            "data": base64.b64encode(jpeg_bytes).decode("ascii"),
                        }
                    },
                    {"text": _build_prompt(known_items)},
                ]
            }
        ],
        "generationConfig": {
            "temperature": 0.1,
            "responseMimeType": "application/json",
            "responseSchema": {
                "type": "OBJECT",
                "properties": {
                    "item_name": {"type": "STRING"},
                    "category": {"type": "STRING"},
                    "matched_item_id": {"type": "STRING"},
                    "estimated_count": {"type": "INTEGER"},
                    "estimated_unit_weight_g": {"type": "NUMBER"},
                    "estimated_total_weight_g": {"type": "NUMBER"},
                    "confidence": {"type": "NUMBER"},
                    "note": {"type": "STRING"},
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
            },
        },
    }

    req = urllib.request.Request(
        url,
        data=json.dumps(body).encode("utf-8"),
        headers={
            "Content-Type": "application/json",
            "x-goog-api-key": key,
        },
        method="POST",
    )

    try:
        with urllib.request.urlopen(req, timeout=timeout_s) as resp:
            payload = json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        if exc.code == 429:
            return {"ok": False, "error": "Gemini rate limit reached (HTTP 429)"}
        if exc.code in (401, 403):
            return {"ok": False, "error": f"Gemini authentication failed (HTTP {exc.code})"}
        if exc.code == 404:
            return {"ok": False, "error": f"Gemini model '{chosen_model}' not found (HTTP 404)"}
        return {"ok": False, "error": f"Gemini HTTP error {exc.code}"}
    except Exception as exc:
        return {"ok": False, "error": f"Gemini request failed: {exc}"}

    try:
        parsed = _parse_model_json(_extract_response_text(payload))
    except Exception as exc:
        return {"ok": False, "error": f"Gemini response parse error: {exc}"}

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

"""Computer Vision analyzer for Dargy Hybrid Laptop Hub.

Uses OpenCV, Pillow, and ImageHash (already installed in the environment), plus
optional zero-shot AI recognition via `services.gemini_vision` and local
`services.ollama_vision`:
1. Reference matching: pHash similarity + HSV color histogram correlation.
2. Object contour estimator: detects distinct items on the drawer tray and
   produces an annotated JPEG overlay for inspection.
3. Optional 3-tier AI fallback: Gemini Flash (when `GEMINI_API_KEY` is set) ->
   local Ollama (`qwen2.5vl:3b` when running) -> local OpenCV/pHash result.

Stays strictly honest: when no reference photos exist or match confidence is low,
results are flagged `needs_verification` instead of guessing item types.
"""

from __future__ import annotations

import io
from typing import Any, Callable, Dict, List, Optional, Tuple

import cv2
import imagehash
import numpy as np
from PIL import Image

from services import gemini_vision, ollama_vision


def _hsv_hist(bgr: np.ndarray) -> np.ndarray:
    hsv = cv2.cvtColor(bgr, cv2.COLOR_BGR2HSV)
    hist = cv2.calcHist([hsv], [0, 1], None, [24, 24], [0, 180, 0, 256])
    cv2.normalize(hist, hist, 0, 1, cv2.NORM_MINMAX)
    return hist


def _bytes_to_bgr(jpeg_bytes: bytes) -> np.ndarray:
    arr = np.frombuffer(jpeg_bytes, dtype=np.uint8)
    bgr = cv2.imdecode(arr, cv2.IMREAD_COLOR)
    if bgr is None:
        raise ValueError("Invalid JPEG image bytes")
    return bgr


def detect_and_annotate_objects(jpeg_bytes: bytes) -> Tuple[int, bytes]:
    """Count distinct foreground blobs inside the drawer tray and draw clean bounding boxes."""
    bgr = _bytes_to_bgr(jpeg_bytes)
    h, w = bgr.shape[:2]
    # Crop inside outer drawer walls/watermark bars (top/bottom 34px, sides 28px)
    y0, y1 = min(38, h // 6), max(h - 36, (h * 5) // 6)
    x0, x1 = min(34, w // 10), max(w - 34, (w * 9) // 10)
    roi = bgr[y0:y1, x0:x1]

    gray = cv2.cvtColor(roi, cv2.COLOR_BGR2GRAY)
    blur = cv2.GaussianBlur(gray, (5, 5), 0)
    edges = cv2.Canny(blur, 45, 130)
    kernel = cv2.getStructuringElement(cv2.MORPH_RECT, (5, 5))
    closed = cv2.morphologyEx(edges, cv2.MORPH_CLOSE, kernel)
    contours, _ = cv2.findContours(closed, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)

    annotated = bgr.copy()
    cv2.rectangle(annotated, (x0, y0), (x1, y1), (100, 116, 139), 1)
    boxes: List[Tuple[int, int, int, int]] = []
    min_area = max(90, (roi.shape[0] * roi.shape[1]) * 0.0005)
    max_area = (roi.shape[0] * roi.shape[1]) * 0.25

    for c in contours:
        area = cv2.contourArea(c)
        if area < min_area or area > max_area:
            continue
        bx, by, bw, bh = cv2.boundingRect(c)
        # Skip thin full-span tray divider lines
        if bw > roi.shape[1] * 0.65 or bh > roi.shape[0] * 0.65:
            continue
        boxes.append((x0 + bx, y0 + by, bw, bh))

    for idx, (bx, by, bw, bh) in enumerate(boxes, start=1):
        cv2.rectangle(annotated, (bx, by), (bx + bw, by + bh), (56, 189, 248), 2)
        cv2.putText(annotated, str(idx), (bx, max(y0 + 12, by - 3)), cv2.FONT_HERSHEY_SIMPLEX, 0.4, (248, 250, 252), 1, cv2.LINE_AA)

    label = f"CV Contour Estimate: {len(boxes)} object(s)"
    cv2.rectangle(annotated, (8, 36), (275, 60), (8, 13, 24), -1)
    cv2.putText(annotated, label, (14, 52), cv2.FONT_HERSHEY_SIMPLEX, 0.5, (56, 189, 248), 1, cv2.LINE_AA)

    ok, enc = cv2.imencode(".jpg", annotated, [int(cv2.IMWRITE_JPEG_QUALITY), 85])
    if not ok:
        raise RuntimeError("Failed to encode annotated JPEG")
    return len(boxes), enc.tobytes()


def _build_ai_result(
    ai_res: Dict[str, Any],
    obj_count: int,
    annotated_jpg: bytes,
    fallback_note: str = "",
) -> Dict[str, Any]:
    conf = float(ai_res.get("confidence", 0.0))
    item_id = ai_res.get("item_id") or None
    est_count = int(ai_res.get("estimated_count") or 0)
    est_unit_g = round(max(0.0, float(ai_res.get("estimated_unit_weight_g") or 0.0)), 2)
    est_total_g = round(max(0.0, float(ai_res.get("estimated_total_weight_g") or 0.0)), 2)
    if est_total_g == 0.0 and est_unit_g > 0.0 and est_count > 0:
        est_total_g = round(est_unit_g * est_count, 2)
    category = ai_res.get("category") or "Unknown"
    note = ai_res.get("note") or ai_res.get("item_name") or "Identified by AI vision."
    if est_count > 0 and est_total_g > 0:
        note = f"{note} (AI est.: {est_count} item(s), ~{est_unit_g:g}g each, ~{est_total_g:g}g total; OpenCV contours: {obj_count})"
    elif est_count > 0:
        note = f"{note} (AI est. count: {est_count}, OpenCV contours: {obj_count})"
    elif category.lower() == "empty":
        note = f"{note} (OpenCV contours: {obj_count})"
    if fallback_note:
        note = f"{note} [Fallback: {fallback_note}]"

    if item_id and conf >= 0.65:
        status = "matched"
    elif conf >= 0.45:
        status = "uncertain"
    else:
        status = "needs_verification"

    return {
        "status": status,
        "predicted_category": category,
        "predicted_item_id": item_id,
        "confidence": conf,
        "engine": ai_res.get("engine", "ai"),
        "object_count_est": est_count if est_count > 0 else obj_count,
        "estimated_unit_weight_g": est_unit_g,
        "estimated_total_weight_g": est_total_g,
        "annotated_jpeg": annotated_jpg,
        "note": note,
    }


def _try_ai_backends(
    mode: str,
    jpeg_bytes: bytes,
    known_items: Optional[List[Dict[str, str]]],
    gemini_fn: Optional[Callable[[bytes, Optional[List[Dict[str, str]]]], Dict[str, Any]]],
    ollama_fn: Optional[Callable[[bytes, Optional[List[Dict[str, str]]]], Dict[str, Any]]],
) -> Tuple[Optional[Dict[str, Any]], List[str]]:
    """Run Gemini Flash and/or Ollama fallback according to `mode`, collecting errors."""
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
        g_res = call_gemini(jpeg_bytes, known_items)
        if g_res.get("ok"):
            return g_res, errors
        errors.append(str(g_res.get("error") or "Gemini unavailable"))

    if use_ollama:
        call_ollama = ollama_fn or (
            lambda img, items: ollama_vision.identify_drawer_jpeg(img, known_items=items)
        )
        o_res = call_ollama(jpeg_bytes, known_items)
        if o_res.get("ok"):
            return o_res, errors
        errors.append(str(o_res.get("error") or "Ollama unavailable"))

    return None, errors


def analyze_capture(
    jpeg_bytes: bytes,
    references: List[Dict[str, str]],
    known_items: Optional[List[Dict[str, str]]] = None,
    gemini_fn: Optional[Callable[[bytes, Optional[List[Dict[str, str]]]], Dict[str, Any]]] = None,
    cv_mode: Optional[str] = None,
    ollama_fn: Optional[Callable[[bytes, Optional[List[Dict[str, str]]]], Dict[str, Any]]] = None,
    ai_weight_mode: bool = False,
) -> Dict[str, Any]:
    """Run hybrid pHash + HSV matching, contour counting, Gemini Flash, and Ollama fallback."""
    bgr = _bytes_to_bgr(jpeg_bytes)
    query_hist = _hsv_hist(bgr)
    with Image.open(io.BytesIO(jpeg_bytes)) as im:
        query_hash = imagehash.phash(im.convert("RGB"))

    obj_count, annotated_jpg = detect_and_annotate_objects(jpeg_bytes)

    mode = (cv_mode or gemini_vision.get_cv_mode()).strip().lower()
    fallback_errors: List[str] = []

    # Modes "gemini", "ollama", or AI weight-estimation mode: try AI first.
    if mode in ("gemini", "ollama") or (ai_weight_mode and mode != "local"):
        effective_mode = mode if mode in ("gemini", "ollama") else "auto"
        ai_res, errs = _try_ai_backends(effective_mode, jpeg_bytes, known_items, gemini_fn, ollama_fn)
        if ai_res is not None:
            return _build_ai_result(ai_res, obj_count, annotated_jpg, "; ".join(errs))
        fallback_errors.extend(errs)

    if not references:
        local_result = {
            "status": "needs_verification",
            "predicted_category": "Unknown",
            "predicted_item_id": None,
            "confidence": 0.0,
            "engine": "opencv_contour",
            "object_count_est": obj_count,
            "estimated_unit_weight_g": 0.0,
            "estimated_total_weight_g": 0.0,
            "annotated_jpeg": annotated_jpg,
            "note": f"No reference photos registered yet ({obj_count} visual contour(s) found); verify item manually.",
        }
    else:
        best_score = -1.0
        best_item = ""
        best_cat = "Unknown"
        best_dist = 64
        for ref in references:
            try:
                with Image.open(ref["path"]) as rim:
                    ref_hash = imagehash.phash(rim.convert("RGB"))
                ref_bgr = cv2.imread(ref["path"], cv2.IMREAD_COLOR)
                if ref_bgr is None:
                    continue
                ref_hist = _hsv_hist(ref_bgr)
                dist = int(query_hash - ref_hash)
                phash_sim = max(0.0, 1.0 - (dist / 32.0))
                hist_sim = max(0.0, float(cv2.compareHist(query_hist, ref_hist, cv2.HISTCMP_CORREL)))
                score = 0.65 * phash_sim + 0.35 * hist_sim
                if score > best_score:
                    best_score = score
                    best_item = ref["item_id"]
                    best_cat = ref["category"]
                    best_dist = dist
            except Exception:
                continue

        conf = round(max(0.0, min(1.0, best_score)), 2)
        if conf >= 0.72:
            local_result = {
                "status": "matched",
                "predicted_category": best_cat,
                "predicted_item_id": best_item,
                "confidence": conf,
                "engine": "opencv_phash_hsv",
                "object_count_est": obj_count,
                "annotated_jpeg": annotated_jpg,
                "note": f"Matched {best_item} (pHash dist={best_dist}, {obj_count} contour(s)).",
            }
        else:
            local_result = {
                "status": "needs_verification" if conf < 0.45 else "uncertain",
                "predicted_category": best_cat if conf >= 0.45 else "Unknown",
                "predicted_item_id": best_item if conf >= 0.45 else None,
                "confidence": conf,
                "engine": "opencv_phash_hsv",
                "object_count_est": obj_count,
                "annotated_jpeg": annotated_jpg,
                "note": f"Low match confidence ({int(conf * 100)}%, {obj_count} contour(s)); verify manually.",
            }

    # Mode "auto": only invoke Gemini -> Ollama when local reference matching is unsure/missing.
    if mode == "auto" and local_result["status"] != "matched":
        ai_res, errs = _try_ai_backends(mode, jpeg_bytes, known_items, gemini_fn, ollama_fn)
        if ai_res is not None:
            return _build_ai_result(ai_res, obj_count, annotated_jpg, "; ".join(errs))
        fallback_errors.extend(errs)

    if fallback_errors:
        local_result["note"] = f"{local_result['note']} [Fallback: {'; '.join(fallback_errors)}]"
    return local_result

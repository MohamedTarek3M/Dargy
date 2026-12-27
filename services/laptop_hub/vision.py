"""Computer Vision analyzer for Dargy Hybrid Laptop Hub.

Uses OpenCV, Pillow, and ImageHash (already installed in the environment):
1. Reference matching: pHash similarity + HSV color histogram correlation.
2. Object contour estimator: detects distinct items on the drawer tray and
   produces an annotated JPEG overlay for inspection.

Stays strictly honest: when no reference photos exist or match confidence is low,
results are flagged `needs_verification` instead of guessing item types.
"""

from __future__ import annotations

import io
from typing import Any, Dict, List, Tuple

import cv2
import imagehash
import numpy as np
from PIL import Image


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


def analyze_capture(jpeg_bytes: bytes, references: List[Dict[str, str]]) -> Dict[str, Any]:
    """Run hybrid pHash + HSV histogram reference matching + contour counting."""
    bgr = _bytes_to_bgr(jpeg_bytes)
    query_hist = _hsv_hist(bgr)
    with Image.open(io.BytesIO(jpeg_bytes)) as im:
        query_hash = imagehash.phash(im.convert("RGB"))

    obj_count, annotated_jpg = detect_and_annotate_objects(jpeg_bytes)

    if not references:
        return {
            "status": "needs_verification",
            "predicted_category": "Unknown",
            "predicted_item_id": None,
            "confidence": 0.0,
            "engine": "opencv_contour",
            "object_count_est": obj_count,
            "annotated_jpeg": annotated_jpg,
            "note": f"No reference photos registered yet ({obj_count} visual contour(s) found); verify item manually.",
        }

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
        return {
            "status": "matched",
            "predicted_category": best_cat,
            "predicted_item_id": best_item,
            "confidence": conf,
            "engine": "opencv_phash_hsv",
            "object_count_est": obj_count,
            "annotated_jpeg": annotated_jpg,
            "note": f"Matched {best_item} (pHash dist={best_dist}, {obj_count} contour(s)).",
        }
    return {
        "status": "needs_verification" if conf < 0.45 else "uncertain",
        "predicted_category": best_cat if conf >= 0.45 else "Unknown",
        "predicted_item_id": best_item if conf >= 0.45 else None,
        "confidence": conf,
        "engine": "opencv_phash_hsv",
        "object_count_est": obj_count,
        "annotated_jpeg": annotated_jpg,
        "note": f"Low match confidence ({int(conf * 100)}%, {obj_count} contour(s)); verify manually.",
    }

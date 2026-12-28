"""Thread-safe SQLite persistence layer for the Dargy Hybrid Laptop Hub."""

from __future__ import annotations

import json
from pathlib import Path
import sqlite3
import threading
import time
from typing import Any, Dict, List, Optional


class HubDatabase:
    """Stores drawers, items, weight samples, events, captures, recognitions, and settings in SQLite."""

    def __init__(self, db_path: Path, media_dir: Path):
        self.db_path = Path(db_path)
        self.media_dir = Path(media_dir)
        self.captures_dir = self.media_dir / "captures"
        self.refs_dir = self.media_dir / "refs"
        self.captures_dir.mkdir(parents=True, exist_ok=True)
        self.refs_dir.mkdir(parents=True, exist_ok=True)
        self.db_path.parent.mkdir(parents=True, exist_ok=True)

        self._lock = threading.RLock()
        self._conn = sqlite3.connect(str(self.db_path), check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        self._conn.execute("PRAGMA journal_mode=WAL;")
        self._conn.execute("PRAGMA foreign_keys=ON;")
        self._init_schema()

    def close(self) -> None:
        with self._lock:
            self._conn.close()

    def _init_schema(self) -> None:
        with self._lock, self._conn:
            self._conn.executescript(
                """
                CREATE TABLE IF NOT EXISTS drawers (
                    id TEXT PRIMARY KEY,
                    name TEXT NOT NULL,
                    active_item_id TEXT,
                    empty_container_g REAL NOT NULL DEFAULT 0.0,
                    last_capture_id TEXT,
                    last_activity_ts INTEGER NOT NULL DEFAULT 0,
                    updated_at INTEGER NOT NULL DEFAULT 0
                );

                CREATE TABLE IF NOT EXISTS items (
                    id TEXT PRIMARY KEY,
                    drawer_id TEXT NOT NULL,
                    name TEXT NOT NULL,
                    category TEXT NOT NULL DEFAULT 'Miscellaneous',
                    description TEXT NOT NULL DEFAULT '',
                    quantity INTEGER NOT NULL DEFAULT 0,
                    unit_weight_g REAL NOT NULL DEFAULT 0.0,
                    measured_weight_g REAL NOT NULL DEFAULT 0.0,
                    min_threshold INTEGER NOT NULL DEFAULT 0,
                    ref_image_path TEXT,
                    confidence REAL NOT NULL DEFAULT 0.0,
                    source TEXT NOT NULL DEFAULT 'user_verified',
                    needs_verification INTEGER NOT NULL DEFAULT 0,
                    updated_at INTEGER NOT NULL DEFAULT 0
                );

                CREATE TABLE IF NOT EXISTS sensor_samples (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    drawer_id TEXT NOT NULL,
                    ts_ms INTEGER NOT NULL,
                    raw INTEGER NOT NULL,
                    weight_g REAL NOT NULL,
                    stable INTEGER NOT NULL DEFAULT 1,
                    source TEXT NOT NULL DEFAULT 'hardware'
                );
                CREATE INDEX IF NOT EXISTS idx_samples_drawer_ts ON sensor_samples(drawer_id, ts_ms DESC);

                CREATE TABLE IF NOT EXISTS events (
                    id TEXT PRIMARY KEY,
                    ts INTEGER NOT NULL,
                    drawer_id TEXT NOT NULL,
                    type TEXT NOT NULL,
                    source TEXT NOT NULL,
                    detail TEXT NOT NULL,
                    item_id TEXT,
                    delta_g REAL NOT NULL DEFAULT 0.0,
                    delta_qty INTEGER NOT NULL DEFAULT 0
                );
                CREATE INDEX IF NOT EXISTS idx_events_ts ON events(ts DESC);

                CREATE TABLE IF NOT EXISTS captures (
                    id TEXT PRIMARY KEY,
                    drawer_id TEXT NOT NULL,
                    path TEXT NOT NULL,
                    size_bytes INTEGER NOT NULL,
                    trigger TEXT NOT NULL,
                    ts INTEGER NOT NULL,
                    object_count_est INTEGER,
                    annotated_path TEXT
                );
                CREATE INDEX IF NOT EXISTS idx_captures_ts ON captures(ts DESC);

                CREATE TABLE IF NOT EXISTS recognitions (
                    id TEXT PRIMARY KEY,
                    capture_id TEXT NOT NULL,
                    drawer_id TEXT NOT NULL,
                    status TEXT NOT NULL,
                    predicted_category TEXT NOT NULL,
                    predicted_item_id TEXT,
                    confidence REAL NOT NULL,
                    engine TEXT NOT NULL,
                    external_cv_available INTEGER NOT NULL DEFAULT 1,
                    verified_by_user INTEGER NOT NULL DEFAULT 0,
                    note TEXT NOT NULL DEFAULT '',
                    object_count_est INTEGER,
                    ts INTEGER NOT NULL
                );
                CREATE INDEX IF NOT EXISTS idx_rec_ts ON recognitions(ts DESC);

                CREATE TABLE IF NOT EXISTS kv_settings (
                    key TEXT PRIMARY KEY,
                    value_json TEXT NOT NULL
                );
                """
            )
            cur = self._conn.execute("SELECT COUNT(*) FROM drawers").fetchone()
            if cur[0] == 0:
                self._conn.execute(
                    "INSERT INTO drawers(id, name, active_item_id, empty_container_g, last_capture_id, last_activity_ts, updated_at) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?)",
                    ("drawer-1", "Main Storage Drawer", None, 0.0, None, int(time.time()), int(time.time())),
                )

    def seed_defaults_if_empty(self, settings: Dict[str, Any], seed_demo_items: bool = False) -> None:
        with self._lock, self._conn:
            if self._conn.execute("SELECT COUNT(*) FROM kv_settings").fetchone()[0] == 0:
                for k, v in settings.items():
                    self._conn.execute(
                        "INSERT INTO kv_settings(key, value_json) VALUES (?, ?)",
                        (k, json.dumps(v)),
                    )
            if seed_demo_items and self._conn.execute("SELECT COUNT(*) FROM items").fetchone()[0] == 0:
                now_s = int(time.time())
                demo_items = [
                    ("item-0001", "drawer-1", "M4 Brass Standoffs (12mm)", "Electronics", "Hex female-female PCB standoffs", 12, 10.0, 120.0, 5, None, 0.96, "simulated", 0, now_s - 45),
                    ("item-0002", "drawer-1", "Ballpoint Pens (Blue)", "Stationery", "Medium 0.7mm office pens", 6, 8.5, 51.0, 4, None, 1.0, "user_verified", 0, now_s - 900),
                    ("item-0003", "drawer-1", "M5 Stainless Hex Nuts", "Tools", "DIN 934 stainless fasteners", 25, 3.2, 80.0, 15, None, 0.92, "simulated", 0, now_s - 1800),
                    ("item-0004", "drawer-1", "Ceramic Capacitors 100nF", "Electronics", "50V X7R ceramic disc batch (low unit weight)", 40, 0.18, 7.2, 25, None, 0.48, "simulated", 1, now_s - 320),
                ]
                self._conn.executemany(
                    "INSERT INTO items(id, drawer_id, name, category, description, quantity, unit_weight_g, measured_weight_g, min_threshold, ref_image_path, confidence, source, needs_verification, updated_at) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                    demo_items,
                )
                self._conn.execute("UPDATE drawers SET active_item_id='item-0001' WHERE id='drawer-1'")
                self.append_event("system_boot", "system", "Dargy Hybrid Laptop Hub initialized (SQLite + simulation)")
                self.append_event("manual_correction", "user", "User verified Ballpoint Pens (Blue) (qty 6)", item_id="item-0002")
                self.append_event("verification_required", "simulated", "Ceramic Capacitors 100nF near 5kg load-cell resolution limit; review count", item_id="item-0004", delta_g=1.1, delta_qty=6)

    # --- Settings ---
    def get_settings(self) -> Dict[str, Any]:
        with self._lock:
            rows = self._conn.execute("SELECT key, value_json FROM kv_settings").fetchall()
            return {r["key"]: json.loads(r["value_json"]) for r in rows}

    def put_setting(self, key: str, value: Any) -> None:
        with self._lock, self._conn:
            self._conn.execute(
                "INSERT INTO kv_settings(key, value_json) VALUES (?, ?) "
                "ON CONFLICT(key) DO UPDATE SET value_json=excluded.value_json",
                (key, json.dumps(value)),
            )

    # --- Drawers ---
    def get_drawer(self, drawer_id: str = "drawer-1") -> Optional[Dict[str, Any]]:
        with self._lock:
            row = self._conn.execute("SELECT * FROM drawers WHERE id=?", (drawer_id,)).fetchone()
            return dict(row) if row else None

    def update_drawer(self, drawer_id: str, **fields: Any) -> None:
        if not fields:
            return
        allowed = {"name", "active_item_id", "empty_container_g", "last_capture_id", "last_activity_ts", "updated_at"}
        cols = [k for k in fields if k in allowed]
        if not cols:
            return
        sql = "UPDATE drawers SET " + ", ".join(f"{c}=?" for c in cols) + " WHERE id=?"
        vals = [fields[c] for c in cols] + [drawer_id]
        with self._lock, self._conn:
            self._conn.execute(sql, vals)

    # --- Items ---
    def _row_to_item(self, r: sqlite3.Row) -> Dict[str, Any]:
        d = dict(r)
        ref_path = d.pop("ref_image_path", None)
        d["ref_image_url"] = f"/api/inventory/{d['id']}/reference" if ref_path else None
        d["needs_verification"] = bool(d["needs_verification"])
        return d

    def list_items(self, search: str = "", category: str = "", drawer_id: str = "") -> List[Dict[str, Any]]:
        sql = "SELECT * FROM items WHERE 1=1"
        params: List[Any] = []
        if drawer_id:
            sql += " AND drawer_id=?"
            params.append(drawer_id)
        if category:
            sql += " AND category=?"
            params.append(category)
        if search:
            sql += " AND (LOWER(name) LIKE ? OR LOWER(description) LIKE ? OR LOWER(category) LIKE ?)"
            pat = f"%{search.lower()}%"
            params.extend([pat, pat, pat])
        sql += " ORDER BY name ASC"
        with self._lock:
            return [self._row_to_item(r) for r in self._conn.execute(sql, params).fetchall()]

    def get_item(self, item_id: str) -> Optional[Dict[str, Any]]:
        with self._lock:
            r = self._conn.execute("SELECT * FROM items WHERE id=?", (item_id,)).fetchone()
            return self._row_to_item(r) if r else None

    def next_item_id(self) -> str:
        with self._lock:
            rows = self._conn.execute("SELECT id FROM items").fetchall()
            mx = 0
            for r in rows:
                if r["id"].startswith("item-"):
                    try:
                        mx = max(mx, int(r["id"][5:]))
                    except ValueError:
                        pass
            return f"item-{mx + 1:04d}"

    def upsert_item(self, item: Dict[str, Any]) -> None:
        with self._lock, self._conn:
            existing = self._conn.execute("SELECT ref_image_path FROM items WHERE id=?", (item["id"],)).fetchone()
            ref_path = item.get("ref_image_path", existing["ref_image_path"] if existing else None)
            self._conn.execute(
                """
                INSERT INTO items(id, drawer_id, name, category, description, quantity, unit_weight_g,
                                  measured_weight_g, min_threshold, ref_image_path, confidence, source,
                                  needs_verification, updated_at)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(id) DO UPDATE SET
                    drawer_id=excluded.drawer_id,
                    name=excluded.name,
                    category=excluded.category,
                    description=excluded.description,
                    quantity=excluded.quantity,
                    unit_weight_g=excluded.unit_weight_g,
                    measured_weight_g=excluded.measured_weight_g,
                    min_threshold=excluded.min_threshold,
                    ref_image_path=COALESCE(excluded.ref_image_path, items.ref_image_path),
                    confidence=excluded.confidence,
                    source=excluded.source,
                    needs_verification=excluded.needs_verification,
                    updated_at=excluded.updated_at
                """,
                (
                    item["id"],
                    item.get("drawer_id", "drawer-1"),
                    item["name"],
                    item.get("category", "Miscellaneous"),
                    item.get("description", ""),
                    int(item.get("quantity", 0)),
                    float(item.get("unit_weight_g", 0.0)),
                    float(item.get("measured_weight_g", 0.0)),
                    int(item.get("min_threshold", 0)),
                    ref_path,
                    float(item.get("confidence", 0.0)),
                    item.get("source", "user_verified"),
                    1 if item.get("needs_verification") else 0,
                    int(item.get("updated_at", time.time())),
                ),
            )

    def delete_item(self, item_id: str) -> bool:
        with self._lock, self._conn:
            row = self._conn.execute("SELECT ref_image_path FROM items WHERE id=?", (item_id,)).fetchone()
            if not row:
                return False
            if row["ref_image_path"]:
                p = Path(row["ref_image_path"])
                if p.exists():
                    p.unlink()
            self._conn.execute("DELETE FROM items WHERE id=?", (item_id,))
            self._conn.execute("UPDATE drawers SET active_item_id=NULL WHERE active_item_id=?", (item_id,))
            return True

    def store_ref_image(self, item_id: str, jpeg_bytes: bytes) -> Optional[Path]:
        if not self.get_item(item_id):
            return None
        path = self.refs_dir / f"{item_id}.jpg"
        path.write_bytes(jpeg_bytes)
        with self._lock, self._conn:
            self._conn.execute("UPDATE items SET ref_image_path=? WHERE id=?", (str(path), item_id))
        return path

    def get_ref_image_bytes(self, item_id: str) -> Optional[bytes]:
        with self._lock:
            row = self._conn.execute("SELECT ref_image_path FROM items WHERE id=?", (item_id,)).fetchone()
            if not row or not row["ref_image_path"]:
                return None
            p = Path(row["ref_image_path"])
            return p.read_bytes() if p.exists() else None

    def list_reference_files(self) -> List[Dict[str, str]]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT id, category, ref_image_path FROM items WHERE ref_image_path IS NOT NULL"
            ).fetchall()
            out = []
            for r in rows:
                p = Path(r["ref_image_path"])
                if p.exists():
                    out.append({"item_id": r["id"], "category": r["category"], "path": str(p)})
            return out

    # --- Sensor samples ---
    def append_sample(self, ts_ms: int, raw: int, weight_g: float, stable: bool, source: str, drawer_id: str = "drawer-1") -> None:
        with self._lock, self._conn:
            self._conn.execute(
                "INSERT INTO sensor_samples(drawer_id, ts_ms, raw, weight_g, stable, source) VALUES (?, ?, ?, ?, ?, ?)",
                (drawer_id, int(ts_ms), int(raw), round(float(weight_g), 2), 1 if stable else 0, source),
            )
            # Keep last 20,000 samples (~hours of high-cadence history without unbounded DB bloat)
            self._conn.execute(
                "DELETE FROM sensor_samples WHERE id NOT IN (SELECT id FROM sensor_samples ORDER BY id DESC LIMIT 20000)"
            )

    def get_recent_samples(self, limit: int = 120, drawer_id: str = "drawer-1") -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT ts_ms, raw, weight_g, stable FROM sensor_samples WHERE drawer_id=? ORDER BY ts_ms DESC LIMIT ?",
                (drawer_id, int(limit)),
            ).fetchall()
            out = [
                {"ts_ms": r["ts_ms"], "raw": r["raw"], "weight_g": r["weight_g"], "stable": bool(r["stable"])}
                for r in reversed(rows)
            ]
            return out

    # --- Events ---
    def append_event(
        self,
        ev_type: str,
        source: str,
        detail: str,
        item_id: Optional[str] = None,
        delta_g: float = 0.0,
        delta_qty: int = 0,
        drawer_id: str = "drawer-1",
        ts: Optional[int] = None,
    ) -> str:
        with self._lock, self._conn:
            cnt = self._conn.execute("SELECT COUNT(*) FROM events").fetchone()[0]
            ev_id = f"evt-{cnt + 1:05d}"
            while self._conn.execute("SELECT 1 FROM events WHERE id=?", (ev_id,)).fetchone():
                cnt += 1
                ev_id = f"evt-{cnt + 1:05d}"
            self._conn.execute(
                "INSERT INTO events(id, ts, drawer_id, type, source, detail, item_id, delta_g, delta_qty) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                (ev_id, int(ts if ts is not None else time.time()), drawer_id, ev_type, source, detail, item_id, round(float(delta_g), 2), int(delta_qty)),
            )
            return ev_id

    def list_events(self, limit: int = 200, ev_type: str = "") -> List[Dict[str, Any]]:
        sql = "SELECT * FROM events"
        params: List[Any] = []
        if ev_type:
            sql += " WHERE type=?"
            params.append(ev_type)
        sql += " ORDER BY ts DESC, rowid DESC LIMIT ?"
        params.append(int(limit))
        with self._lock:
            return [dict(r) for r in self._conn.execute(sql, params).fetchall()]

    # --- Captures & Recognitions ---
    def store_capture(
        self,
        capture_id: str,
        jpeg_bytes: bytes,
        trigger: str,
        drawer_id: str = "drawer-1",
        ts: Optional[int] = None,
        annotated_jpeg: Optional[bytes] = None,
        object_count_est: Optional[int] = None,
    ) -> Dict[str, Any]:
        ts_val = int(ts if ts is not None else time.time())
        cap_path = self.captures_dir / f"{capture_id}.jpg"
        cap_path.write_bytes(jpeg_bytes)
        ann_path_str: Optional[str] = None
        if annotated_jpeg:
            ann_path = self.captures_dir / f"{capture_id}_annotated.jpg"
            ann_path.write_bytes(annotated_jpeg)
            ann_path_str = str(ann_path)

        with self._lock, self._conn:
            self._conn.execute(
                "INSERT OR REPLACE INTO captures(id, drawer_id, path, size_bytes, trigger, ts, object_count_est, annotated_path) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?)",
                (capture_id, drawer_id, str(cap_path), len(jpeg_bytes), trigger, ts_val, object_count_est, ann_path_str),
            )
            self._conn.execute(
                "UPDATE drawers SET last_capture_id=?, last_activity_ts=?, updated_at=? WHERE id=?",
                (capture_id, ts_val, ts_val, drawer_id),
            )
        return {
            "id": capture_id,
            "drawer_id": drawer_id,
            "path": str(cap_path),
            "annotated_path": ann_path_str,
            "size_bytes": len(jpeg_bytes),
            "trigger": trigger,
            "ts": ts_val,
            "object_count_est": object_count_est,
        }

    def get_latest_capture(self) -> Optional[Dict[str, Any]]:
        with self._lock:
            row = self._conn.execute("SELECT * FROM captures ORDER BY ts DESC, rowid DESC LIMIT 1").fetchone()
            return dict(row) if row else None

    def get_capture(self, capture_id: str) -> Optional[Dict[str, Any]]:
        with self._lock:
            row = self._conn.execute("SELECT * FROM captures WHERE id=?", (capture_id,)).fetchone()
            return dict(row) if row else None

    def next_capture_id(self) -> str:
        with self._lock:
            cnt = self._conn.execute("SELECT COUNT(*) FROM captures").fetchone()[0]
            cid = f"cap-{cnt + 1:04d}"
            while self._conn.execute("SELECT 1 FROM captures WHERE id=?", (cid,)).fetchone():
                cnt += 1
                cid = f"cap-{cnt + 1:04d}"
            return cid

    def add_recognition(self, rec: Dict[str, Any]) -> None:
        with self._lock, self._conn:
            self._conn.execute(
                """
                INSERT OR REPLACE INTO recognitions(
                    id, capture_id, drawer_id, status, predicted_category, predicted_item_id,
                    confidence, engine, external_cv_available, verified_by_user, note, object_count_est, ts
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    rec["id"],
                    rec["capture_id"],
                    rec.get("drawer_id", "drawer-1"),
                    rec["status"],
                    rec["predicted_category"],
                    rec.get("predicted_item_id"),
                    float(rec["confidence"]),
                    rec.get("engine", "opencv_phash"),
                    1 if rec.get("external_cv_available", True) else 0,
                    1 if rec.get("verified_by_user") else 0,
                    rec.get("note", ""),
                    rec.get("object_count_est"),
                    int(rec.get("ts", time.time())),
                ),
            )

    def list_recognitions(self, limit: int = 50) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM recognitions ORDER BY ts DESC, rowid DESC LIMIT ?",
                (int(limit),),
            ).fetchall()
            out = []
            for r in rows:
                d = dict(r)
                d["external_cv_available"] = bool(d["external_cv_available"])
                d["verified_by_user"] = bool(d["verified_by_user"])
                out.append(d)
            return out

    def get_recognition(self, rec_id: str) -> Optional[Dict[str, Any]]:
        with self._lock:
            row = self._conn.execute("SELECT * FROM recognitions WHERE id=?", (rec_id,)).fetchone()
            if not row:
                return None
            d = dict(row)
            d["external_cv_available"] = bool(d["external_cv_available"])
            d["verified_by_user"] = bool(d["verified_by_user"])
            return d

    def verify_recognition(self, rec_id: str, category: str, item_id: Optional[str]) -> bool:
        with self._lock, self._conn:
            cur = self._conn.execute(
                "UPDATE recognitions SET status='verified', verified_by_user=1, confidence=1.0, predicted_category=?, predicted_item_id=? WHERE id=?",
                (category, item_id or None, rec_id),
            )
            return cur.rowcount > 0

    def stats(self) -> Dict[str, Any]:
        with self._lock:
            return {
                "items": self._conn.execute("SELECT COUNT(*) FROM items").fetchone()[0],
                "samples": self._conn.execute("SELECT COUNT(*) FROM sensor_samples").fetchone()[0],
                "events": self._conn.execute("SELECT COUNT(*) FROM events").fetchone()[0],
                "captures": self._conn.execute("SELECT COUNT(*) FROM captures").fetchone()[0],
                "db_bytes": self.db_path.stat().st_size if self.db_path.exists() else 0,
            }

    def export_backup(self) -> Dict[str, Any]:
        drawer = self.get_drawer("drawer-1")
        return {
            "schema_version": 1,
            "exported_at": int(time.time()),
            "settings": self.get_settings(),
            "drawers": [drawer] if drawer else [],
            "items": self.list_items(),
        }

    def import_restore(self, payload: Dict[str, Any]) -> None:
        if payload.get("schema_version") != 1 or not isinstance(payload.get("items"), list):
            raise ValueError("Invalid backup payload: expected schema_version=1 and items[]")
        with self._lock, self._conn:
            self._conn.execute("DELETE FROM items")
            for it in payload["items"]:
                if not it.get("id") or not it.get("name"):
                    continue
                self.upsert_item(it)
            if isinstance(payload.get("drawers"), list) and payload["drawers"]:
                d = payload["drawers"][0]
                if d.get("id"):
                    self.update_drawer(
                        d["id"],
                        name=d.get("name", "Main Storage Drawer"),
                        active_item_id=d.get("active_item_id"),
                        empty_container_g=float(d.get("empty_container_g", 0.0)),
                    )

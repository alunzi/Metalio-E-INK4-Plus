"""Device registry, per-device settings, and the terminal file registry.

The terminal (device) is a thin client: anything it can produce or store is
registered here as a "device file" with an open-ended `kind` slug. New terminal
features can publish new kinds without gateway changes; the AI (LLM tools)
discovers and reads them through the same registry.
"""
from __future__ import annotations

import re
import shutil
from pathlib import Path

from .config import get_settings
from .db import connect, dumps, loads, new_id, now_iso

KIND_RE = re.compile(r"^[a-z0-9_-]{1,24}$")
BUILTIN_KINDS = ("recording", "note", "screenshot", "document", "log", "other")


class DeviceFileError(Exception):
    pass


def ensure_device(device_id: str, info: dict | None = None) -> dict:
    device_id = (device_id or "").strip()
    if not device_id:
        device_id = "unknown"
    ts = now_iso()
    with connect() as con:
        row = con.execute("SELECT * FROM devices WHERE device_id=?", (device_id,)).fetchone()
        if row is None:
            con.execute(
                "INSERT INTO devices(device_id, first_seen, last_seen, info, settings) VALUES(?,?,?,?,?)",
                (device_id, ts, ts, dumps(info or {}), "{}"),
            )
        else:
            merged = loads(row["info"], {})
            if info:
                merged.update(info)
            con.execute(
                "UPDATE devices SET last_seen=?, info=? WHERE device_id=?",
                (ts, dumps(merged), device_id),
            )
    return get_device(device_id) or {"device_id": device_id, "info": {}, "settings": {}}


def get_device(device_id: str) -> dict | None:
    with connect() as con:
        row = con.execute("SELECT * FROM devices WHERE device_id=?", (device_id,)).fetchone()
    if row is None:
        return None
    return {
        "device_id": row["device_id"],
        "first_seen": row["first_seen"],
        "last_seen": row["last_seen"],
        "info": loads(row["info"], {}),
        "settings": loads(row["settings"], {}),
    }


def get_device_settings(device_id: str) -> dict:
    device = get_device(device_id)
    return dict(device["settings"]) if device else {}


# ---------------------------------------------------------------- device files

def _safe_name(name: str) -> str:
    name = (name or "file").strip().replace("\\", "/").split("/")[-1]
    name = re.sub(r"[\x00-\x1f<>:\"|?*]", "_", name)
    return name[:120] or "file"


def normalize_kind(kind: str | None) -> str:
    kind = (kind or "other").strip().lower()
    return kind if KIND_RE.match(kind) else "other"


def create_file_record(
    *,
    device_id: str,
    kind: str,
    name: str,
    path: Path,
    size: int,
    sha256: str = "",
    mime: str = "application/octet-stream",
    duration_ms: int = 0,
    meta: dict | None = None,
    file_id: str | None = None,
) -> dict:
    device_id = device_id or "unknown"
    ensure_device(device_id)
    file_id = file_id or new_id("f")
    ts = now_iso()
    with connect() as con:
        con.execute(
            "INSERT INTO device_files(id, device_id, kind, name, path, size, sha256, mime, duration_ms, status, "
            "text, meta, created_at, updated_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            (
                file_id,
                device_id,
                normalize_kind(kind),
                _safe_name(name),
                str(path),
                int(size),
                sha256,
                mime,
                int(duration_ms),
                "uploaded",
                "",
                dumps(meta or {}),
                ts,
                ts,
            ),
        )
    return get_file(file_id) or {}


def _row_to_file(row, include_text: bool = False) -> dict:
    item = {
        "id": row["id"],
        "device_id": row["device_id"],
        "kind": row["kind"],
        "name": row["name"],
        "path": row["path"],
        "size": row["size"],
        "sha256": row["sha256"],
        "mime": row["mime"],
        "duration_ms": row["duration_ms"],
        "status": row["status"],
        "meta": loads(row["meta"], {}),
        "created_at": row["created_at"],
        "updated_at": row["updated_at"],
    }
    if include_text:
        item["text"] = row["text"]
    return item


def get_file(file_id: str, *, include_text: bool = False) -> dict | None:
    with connect() as con:
        row = con.execute("SELECT * FROM device_files WHERE id=?", (file_id,)).fetchone()
    return _row_to_file(row, include_text) if row else None


def list_files(device_id: str | None = None, kind: str | None = None, limit: int = 50) -> list[dict]:
    clauses, params = [], []
    if device_id:
        clauses.append("device_id=?")
        params.append(device_id)
    if kind:
        clauses.append("kind=?")
        params.append(normalize_kind(kind))
    where = (" WHERE " + " AND ".join(clauses)) if clauses else ""
    params.append(max(1, min(limit, 200)))
    with connect() as con:
        rows = con.execute(
            f"SELECT * FROM device_files{where} ORDER BY created_at DESC LIMIT ?", params
        ).fetchall()
    return [_row_to_file(r) for r in rows]


def update_file(file_id: str, **fields) -> None:
    allowed = {"status", "text", "duration_ms", "mime", "name", "meta"}
    sets, params = [], []
    for key, value in fields.items():
        if key not in allowed:
            continue
        sets.append(f"{key}=?")
        params.append(dumps(value) if key == "meta" else value)
    if not sets:
        return
    sets.append("updated_at=?")
    params.append(now_iso())
    params.append(file_id)
    with connect() as con:
        con.execute(f"UPDATE device_files SET {', '.join(sets)} WHERE id=?", params)


def delete_file(file_id: str) -> bool:
    item = get_file(file_id)
    if not item:
        return False
    path = Path(get_settings().files_dir / safe_device_id(item["device_id"]) / file_id)
    with connect() as con:
        con.execute("DELETE FROM device_files WHERE id=?", (file_id,))
    if path.exists():
        try:
            path.unlink()
        except OSError:
            pass
    return True


def safe_device_id(device_id: str) -> str:
    return re.sub(r"[^A-Za-z0-9._-]", "_", (device_id or "unknown").strip()) or "unknown"


def file_storage_path(device_id: str, file_id: str, name: str = "") -> Path:
    folder = get_settings().files_dir / safe_device_id(device_id)
    folder.mkdir(parents=True, exist_ok=True)
    suffix = Path(name).suffix.lower() if name else ""
    return folder / f"{file_id}{suffix}"


def ensure_storage_dirs() -> None:
    settings = get_settings()
    for folder in (settings.files_dir, settings.docs_dir, settings.uploads_dir, settings.archive_dir):
        folder.mkdir(parents=True, exist_ok=True)


def remove_all_device_files(device_id: str) -> None:
    folder = get_settings().files_dir / safe_device_id(device_id)
    if folder.exists():
        shutil.rmtree(folder, ignore_errors=True)

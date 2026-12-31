"""Human-readable archive for recordings, transcripts and minutes.

The gateway keeps an opaque id-based store under ``DATA_DIR`` for its own use.
Everything a person may want to open directly on the NAS (FNOS file manager,
SMB, phone app) is also copied into ``ARCHIVE_DIR`` with real names and date
folders::

    <ARCHIVE_DIR>/recordings/2026/2026-12/
        20261230_1012_项目周会/
            ├── 20261230_1012_项目周会.wav  原始录音
            ├── 转写全文.txt                ASR 全文
            ├── 会议纪要.md                 LLM 整理的结构化纪要
            ├── 会议纪要.docx
            └── info.json                  设备/时长/文档 id 等元数据

Non-recording documents created through the API go to
``<ARCHIVE_DIR>/documents/<YYYY>/<YYYY-MM>/<title>.md|.docx``.

The archive is append/update only: deleting a file in the gateway does not
delete the archived copy, so the user owns the folder's lifecycle.
"""
from __future__ import annotations

import json
import logging
import os
import re
import shutil
from datetime import datetime
from pathlib import Path

from . import documents
from .config import get_settings
from .timeutil import now_local

logger = logging.getLogger(__name__)

_ILLEGAL_RE = re.compile(r'[\x00-\x1f<>:"/\\|?*]')


def _safe_component(name: str, fallback: str = "录音", limit: int = 80) -> str:
    text = _ILLEGAL_RE.sub("_", (name or "").strip())
    text = re.sub(r"\s+", " ", text).strip(" .")
    return (text[:limit].strip() or fallback)


def _truncate_utf8(text: str, max_bytes: int) -> str:
    raw = text.encode("utf-8")
    if len(raw) <= max_bytes:
        return text
    return raw[:max(0, max_bytes)].decode("utf-8", "ignore").rstrip(" ._")


def _local_dt(value: str | None) -> datetime:
    if value:
        try:
            return datetime.fromisoformat(value)
        except ValueError:
            pass
    return now_local()


def _atomic_write(path: Path, data: bytes) -> None:
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def archive_root() -> Path:
    root = get_settings().archive_dir
    root.mkdir(parents=True, exist_ok=True)
    return root


# ------------------------------------------------------------------ recordings

def _folder_name(stem: str, created_at: str) -> str:
    dt = _local_dt(created_at)
    stem = _safe_component(stem, "录音")
    if stem.startswith(dt.strftime("%Y%m%d")) or stem.startswith(dt.strftime("%Y-%m-%d")):
        return stem
    return _safe_component(f"{dt.strftime('%Y-%m-%d_%H%M')}_{stem}")


def _unique_dir(parent: Path, name: str) -> Path:
    candidate = parent / name
    if not candidate.exists():
        return candidate
    for idx in range(2, 100):
        candidate = parent / f"{name}_{idx}"
        if not candidate.exists():
            return candidate
    return parent / f"{name}_{os.getpid()}"


_TIMESTAMP_DIR_RE = re.compile(r"^(\d{8}_\d{4})(?:_\d+)?(?:_.*)?$")


def apply_minutes_title(folder: Path, title: str) -> Path:
    """Append the AI-generated topic to the recording folder name.

    Folder starts as the device timestamp (``20261230_1151``) and becomes
    ``20261230_1151_项目周会`` once minutes are generated, so the NAS archive
    is readable without opening info.json.  Renames are idempotent: retries
    replace the previous topic instead of stacking suffixes.
    """
    folder = Path(folder)
    if not folder.is_dir():
        return folder
    topic = _safe_component(title, "", limit=24)
    if not topic:
        return folder
    match = _TIMESTAMP_DIR_RE.match(folder.name)
    base = match.group(1) if match else folder.name
    budget = 180 - len(base.encode("utf-8")) - 1
    if budget < 12:
        return folder
    topic = _truncate_utf8(topic, budget)
    if not topic:
        return folder
    if folder.name == f"{base}_{topic}":
        return folder
    target = _unique_dir(folder.parent, f"{base}_{topic}")
    if target == folder:
        return folder
    try:
        os.rename(folder, target)
    except OSError:
        logger.exception("rename archive folder failed: %s -> %s", folder, target)
        return folder
    return target


def ensure_recording_dir(file: dict) -> Path:
    """Return the per-recording archive folder, reusing it on task retry."""
    meta = file.get("meta") or {}
    recorded = meta.get("archive_dir")
    if recorded:
        path = Path(recorded)
        path.mkdir(parents=True, exist_ok=True)
        return path

    dt = _local_dt(file.get("created_at"))
    base = archive_root() / "recordings" / dt.strftime("%Y") / dt.strftime("%Y-%m")
    base.mkdir(parents=True, exist_ok=True)
    folder = _unique_dir(base, _folder_name(Path(file.get("name") or "").stem, file.get("created_at", "")))
    folder.mkdir(parents=True, exist_ok=True)
    return folder


def archive_recording(file: dict) -> Path:
    """Copy the original recording (WAV) into its archive folder."""
    folder = ensure_recording_dir(file)
    src = Path(file.get("path") or "")
    if not src.is_file():
        raise FileNotFoundError(f"recording source missing: {src}")
    name = Path(file.get("name") or "录音")
    stem = _safe_component(name.stem, "录音")
    suffix = name.suffix.lower() or ".wav"
    target = folder / f"{stem}{suffix}"
    if not target.exists() or target.stat().st_size != src.stat().st_size:
        shutil.copy2(src, target)
    return folder


def write_transcript(folder: Path, transcript: str) -> Path:
    path = folder / "转写全文.txt"
    _atomic_write(path, (transcript or "").strip().encode("utf-8") + b"\n")
    return path


def write_minutes(folder: Path, doc: dict) -> Path:
    _atomic_write(folder / "会议纪要.md", documents.render_markdown(doc).encode("utf-8"))
    _atomic_write(folder / "会议纪要.docx", documents.render_docx(doc))
    return folder / "会议纪要.md"


def write_info(folder: Path, info: dict) -> Path:
    path = folder / "info.json"
    _atomic_write(path, json.dumps(info, ensure_ascii=False, indent=2).encode("utf-8"))
    return path


# ------------------------------------------------------------ generic documents

def archive_document(doc: dict) -> Path:
    """Archive a stand-alone document (note, export, ...) as md + docx."""
    dt = _local_dt(doc.get("created_at"))
    base = archive_root() / "documents" / dt.strftime("%Y") / dt.strftime("%Y-%m")
    base.mkdir(parents=True, exist_ok=True)
    title = _safe_component(doc.get("title") or "文档", "文档", limit=60)
    target = base / f"{title}.md"
    if target.exists():
        target = _unique_dir(base, title).with_suffix(".md")
    _atomic_write(target, documents.render_markdown(doc).encode("utf-8"))
    _atomic_write(target.with_suffix(".docx"), documents.render_docx(doc))
    return target

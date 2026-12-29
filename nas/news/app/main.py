"""FastAPI entrypoint for the daily headlines service."""
from __future__ import annotations

import asyncio
import json
import logging
import os
import re
import secrets
import time
from contextlib import asynccontextmanager
from datetime import datetime
from zoneinfo import ZoneInfo

from fastapi import FastAPI, HTTPException, Request
from fastapi.responses import FileResponse, JSONResponse, Response

from . import publisher
from .config import get_settings
from .scheduler import missed_run_today, start_scheduler, stop_scheduler
from .store import init_db, latest_edition, latest_run

logging.basicConfig(
    level=os.getenv("LOG_LEVEL", "INFO").upper(),
    format="%(asctime)s %(levelname)s [%(name)s] %(message)s",
)
# httpx logs every request at INFO; keep application logs readable.
for _noisy in ("httpx", "httpcore"):
    logging.getLogger(_noisy).setLevel(logging.WARNING)
log = logging.getLogger("news.api")

_DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
_IMAGE_RE = re.compile(r"^[A-Za-z0-9._-]+\.jpg$")
_ARTICLE_FILE_RE = re.compile(r"^\d{8}-\d{3}\.json$")
_today_cache: dict[str, object] = {"key": None, "body": b""}
_bg_tasks: set[asyncio.Task] = set()


def _read_today(settings) -> bytes | None:
    path = settings.today_json
    try:
        stat = path.stat()
    except FileNotFoundError:
        return None
    key = (stat.st_mtime_ns, stat.st_size)
    if _today_cache["key"] != key:
        _today_cache["body"] = path.read_bytes()
        _today_cache["key"] = key
    return _today_cache["body"]  # type: ignore[return-value]


@asynccontextmanager
async def lifespan(_app: FastAPI):
    settings = get_settings()
    for directory in (settings.out_dir, settings.images_dir, settings.archive_dir,
                      settings.articles_dir, settings.data_dir):
        directory.mkdir(parents=True, exist_ok=True)
    init_db(settings.db_path)
    start_scheduler()
    catchup: asyncio.Task | None = None
    if missed_run_today(settings):
        catchup = asyncio.create_task(publisher.run_pipeline(trigger="startup"))
        log.info("startup catch-up triggered")
    try:
        yield
    finally:
        if catchup is not None and not catchup.done():
            catchup.cancel()
        stop_scheduler()


app = FastAPI(title="Metalio News Service", version="1.0.0", lifespan=lifespan)


@app.get("/api/news/today")
def get_today() -> Response:
    settings = get_settings()
    body = _read_today(settings)
    if body is None:
        return JSONResponse(status_code=503, content={"error": "no_edition"})
    return Response(content=body, media_type="application/json", headers={"Cache-Control": "no-cache"})


@app.get("/api/news/health")
def health() -> dict:
    settings = get_settings()
    tz = ZoneInfo(settings.tz)
    return {
        "status": "ok" if settings.today_json.exists() else "empty",
        "today": datetime.now(tz).strftime("%Y-%m-%d"),
        "edition": latest_edition(settings.db_path),
        "last_run": latest_run(settings.db_path),
        "running": publisher.is_running(),
        "ai_enabled": settings.ai_enabled,
        "ai_model": settings.ai_model if settings.ai_enabled else None,
        "sources": settings.sources_yaml.exists(),
        "max_items": settings.max_items,
        "ai_max_items": settings.ai_max_items,
        "archive_days": settings.archive_days,
    }


@app.post("/api/news/refresh")
async def refresh(request: Request) -> JSONResponse:
    settings = get_settings()
    if settings.admin_token:
        supplied = request.headers.get("X-Admin-Token", "")
        if not secrets.compare_digest(supplied, settings.admin_token):
            raise HTTPException(status_code=401, detail="invalid admin token")
    if publisher.is_running():
        raise HTTPException(status_code=409, detail="busy")
    job = f"run-{int(time.time())}"

    async def _runner() -> None:
        result = await publisher.run_pipeline(trigger="manual")
        log.info("manual run finished job=%s result=%s", job, result)

    task = asyncio.create_task(_runner())
    _bg_tasks.add(task)
    task.add_done_callback(_bg_tasks.discard)
    return JSONResponse(status_code=202, content={"job": job, "status": "running"})


@app.get("/api/news/edition/{date}/index.json")
def edition_index(date: str) -> FileResponse:
    """v2 light index (no blocks) for today or any retained date."""
    settings = get_settings()
    if date == "today":
        path = settings.index_json
    elif _DATE_RE.match(date):
        path = settings.archive_dir / date / "index.json"
    else:
        raise HTTPException(status_code=404, detail="not found")
    if not path.is_file():
        raise HTTPException(status_code=404, detail="not found")
    return FileResponse(path, media_type="application/json", headers={"Cache-Control": "no-cache"})


@app.get("/api/news/article/{filename}")
def article_detail(filename: str) -> FileResponse:
    """v2 single article detail, fetched on demand when a row is opened."""
    if not _ARTICLE_FILE_RE.match(filename):
        raise HTTPException(status_code=404, detail="not found")
    settings = get_settings()
    path = settings.articles_dir / filename
    if not path.is_file():
        raise HTTPException(status_code=404, detail="not found")
    return FileResponse(path, media_type="application/json", headers={"Cache-Control": "no-cache"})


@app.get("/api/news/archive")
def archive_list() -> Response:
    """Retained edition dates, newest first."""
    settings = get_settings()
    if settings.archive_json.is_file():
        return Response(content=settings.archive_json.read_bytes(), media_type="application/json",
                        headers={"Cache-Control": "no-cache"})
    entries: list[dict] = []
    if settings.archive_dir.exists():
        for entry in sorted(settings.archive_dir.iterdir(), reverse=True):
            if not entry.is_dir() or not _DATE_RE.match(entry.name):
                continue
            index_path = entry / "index.json"
            if not index_path.is_file():
                continue
            try:
                data = json.loads(index_path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            entries.append({
                "date": entry.name,
                "updated_at": data.get("updated_at", ""),
                "total": data.get("total", 0),
            })
            if len(entries) >= settings.archive_days:
                break
    body = json.dumps({"dates": entries}, ensure_ascii=False).encode("utf-8")
    return Response(content=body, media_type="application/json", headers={"Cache-Control": "no-cache"})


@app.get("/api/news/archive/{date}/today.json")
def archive(date: str) -> FileResponse:
    if not _DATE_RE.match(date):
        raise HTTPException(status_code=404, detail="not found")
    settings = get_settings()
    path = settings.archive_dir / date / "today.json"
    if not path.is_file():
        raise HTTPException(status_code=404, detail="not found")
    return FileResponse(path, media_type="application/json", headers={"Cache-Control": "no-cache"})


@app.get("/news/img/{filename}")
def image(filename: str) -> FileResponse:
    if not _IMAGE_RE.match(filename):
        raise HTTPException(status_code=404, detail="not found")
    settings = get_settings()
    root = settings.images_dir.resolve()
    path = (settings.images_dir / filename).resolve()
    if path.parent != root or not path.is_file():
        raise HTTPException(status_code=404, detail="not found")
    return FileResponse(path, media_type="image/jpeg",
                        headers={"Cache-Control": "public, max-age=86400"})

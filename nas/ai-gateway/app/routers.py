"""HTTP routers: /config, /api/checklist, /api/files, /api/documents, /api/tasks."""
from __future__ import annotations

import hashlib
import json
import re
import shutil
import time
from pathlib import Path
from urllib.parse import quote

from fastapi import APIRouter, HTTPException, Request
from fastapi.responses import FileResponse, JSONResponse, Response

from . import checklist, db, devices, documents, jobs
from .services import get_services

router = APIRouter()

_UPLOAD_ID_RE = re.compile(r"^u-[0-9a-f]{12}$")
_UPLOAD_LOCK = __import__("threading").Lock()
MAX_CHUNK_BYTES = 8 * 1024 * 1024
DEFAULT_CHUNK_BYTES = 1024 * 1024


def _device_id(request: Request, body: dict | None = None) -> str:
    value = (
        request.headers.get("x-device-id")
        or request.headers.get("device-id")
        or (body or {}).get("device_id")
        or request.query_params.get("device_id")
        or ""
    )
    return str(value).strip() or "unknown"


def _fail(message: str, status: int = 400, **extra) -> JSONResponse:
    payload = {"code": 1, "msg": message, **extra}
    return JSONResponse(payload, status_code=status)


async def _read_json(request: Request) -> dict:
    try:
        data = await request.json()
    except Exception:
        return {}
    return data if isinstance(data, dict) else {}


# ------------------------------------------------------------------ health/config

@router.get("/health")
async def health() -> dict:
    return {"ok": True, "service": "metalio-ai-gateway", "time": db.now_iso()}


@router.post("/config")
async def device_config(request: Request) -> JSONResponse:
    settings = get_services().settings
    body = await _read_json(request)
    device_id = _device_id(request, body)
    if settings.allowed_device_ids and device_id not in settings.allowed_device_ids:
        return _fail("device not allowed", status=403)
    info = {key: body[key] for key in ("board", "chip_model", "mac_address", "app_version", "firmware_version") if key in body}
    devices.ensure_device(device_id, info)
    return JSONResponse(
        {
            "websocket": {"url": settings.ws_url, "token": settings.ws_token, "version": 1},
            "server_time": {"timestamp": int(time.time() * 1000)},
        }
    )


# ------------------------------------------------------------------------ checklist

@router.get("/api/checklist/health")
async def checklist_health() -> dict:
    return {"code": 0, "msg": "", "data": {"count": len(checklist.list_items())}}


@router.get("/api/checklist/items")
async def checklist_all() -> dict:
    return {"code": 0, "msg": "", "data": checklist.list_items()}


@router.post("/api/checklist/items")
async def checklist_create(request: Request) -> JSONResponse:
    body = await _read_json(request)
    try:
        item = checklist.add_item(
            str(body.get("title", "")),
            str(body.get("planDate", body.get("plan_date", "")) or ""),
            str(body.get("planTime", body.get("plan_time", "")) or ""),
            str(body.get("status", "pending") or "pending"),
        )
    except checklist.ChecklistError as exc:
        return _fail(str(exc))
    return JSONResponse({"code": 0, "msg": "", "data": item})


@router.post("/api/checklist/items/{item_id}/complete")
async def checklist_complete(item_id: str) -> JSONResponse:
    if not checklist.complete_item(item_id):
        return _fail("待办不存在", status=404)
    return JSONResponse({"code": 0, "msg": ""})


@router.delete("/api/checklist/items/{item_id}")
async def checklist_delete(item_id: str) -> JSONResponse:
    if not checklist.delete_item(item_id):
        return _fail("待办不存在", status=404)
    return JSONResponse({"code": 0, "msg": ""})


# --------------------------------------------------------------------- device files

def _uploads_dir() -> Path:
    path = get_services().settings.uploads_dir
    path.mkdir(parents=True, exist_ok=True)
    return path


def _upload_meta_path(upload_id: str) -> Path:
    return _uploads_dir() / f"{upload_id}.json"


def _upload_part_path(upload_id: str) -> Path:
    return _uploads_dir() / f"{upload_id}.part"


def _load_upload(upload_id: str) -> dict | None:
    if not _UPLOAD_ID_RE.match(upload_id):
        return None
    path = _upload_meta_path(upload_id)
    if not path.exists():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


@router.post("/api/files/upload/init")
async def upload_init(request: Request) -> JSONResponse:
    settings = get_services().settings
    body = await _read_json(request)
    device_id = _device_id(request, body)
    name = str(body.get("name", "file")).strip() or "file"
    try:
        size = int(body.get("size", 0))
    except (TypeError, ValueError):
        size = 0
    if size < 0 or size > settings.max_upload_mb * 1024 * 1024:
        return _fail("文件大小超出限制")
    upload_id = db.new_id("u")
    meta = {
        "upload_id": upload_id,
        "device_id": device_id,
        "kind": devices.normalize_kind(str(body.get("kind", "other"))),
        "name": name,
        "size": size,
        "sha256": str(body.get("sha256", "") or "").lower(),
        "duration_ms": int(body.get("duration_ms", 0) or 0),
        "meta": body.get("meta") if isinstance(body.get("meta"), dict) else {},
        "created_at": db.now_iso(),
    }
    _upload_meta_path(upload_id).write_text(json.dumps(meta, ensure_ascii=False), encoding="utf-8")
    _upload_part_path(upload_id).touch()
    return JSONResponse({"code": 0, "msg": "", "data": {"upload_id": upload_id, "offset": 0, "chunk_size": DEFAULT_CHUNK_BYTES}})


@router.put("/api/files/upload/{upload_id}")
async def upload_chunk(upload_id: str, request: Request) -> JSONResponse:
    meta = _load_upload(upload_id)
    if meta is None:
        return _fail("上传会话不存在", status=404)
    try:
        offset = int(request.query_params.get("offset", "-1"))
    except ValueError:
        offset = -1
    body = await request.body()
    if len(body) > MAX_CHUNK_BYTES:
        return _fail("分片过大")
    part = _upload_part_path(upload_id)
    with _UPLOAD_LOCK:
        current = part.stat().st_size if part.exists() else 0
        if offset != current:
            return _fail("分片偏移不一致", status=409, data={"offset": current})
        if meta["size"] and current + len(body) > meta["size"]:
            return _fail("超过声明的文件大小")
        with part.open("ab") as fh:
            fh.write(body)
        new_size = current + len(body)
    return JSONResponse({"code": 0, "msg": "", "data": {"received": new_size}})


@router.post("/api/files/upload/{upload_id}/complete")
async def upload_complete(upload_id: str, request: Request) -> JSONResponse:
    meta = _load_upload(upload_id)
    if meta is None:
        return _fail("上传会话不存在", status=404)
    body = await _read_json(request)
    part = _upload_part_path(upload_id)
    if not part.exists():
        return _fail("上传文件不存在", status=404)
    size = part.stat().st_size
    if meta["size"] and size != meta["size"]:
        return _fail(f"文件未传完（{size}/{meta['size']} 字节）", status=400)
    digest = hashlib.sha256()
    with part.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            digest.update(chunk)
    actual_sha = digest.hexdigest()
    if meta["sha256"] and meta["sha256"] != actual_sha:
        return _fail("文件校验失败", status=400)

    file_id = db.new_id("f")
    target = devices.file_storage_path(meta["device_id"], file_id, meta["name"])
    with _UPLOAD_LOCK:
        shutil.move(str(part), str(target))
    record = devices.create_file_record(
        device_id=meta["device_id"],
        kind=meta["kind"],
        name=meta["name"],
        path=target,
        size=size,
        sha256=actual_sha,
        mime=str(body.get("mime", "") or ""),
        duration_ms=int(meta.get("duration_ms") or 0),
        meta={**meta.get("meta", {}), **({"request_meta": body["meta"]} if isinstance(body.get("meta"), dict) else {})},
        file_id=file_id,
    )
    try:
        _upload_meta_path(upload_id).unlink()
    except OSError:
        pass

    task_id = ""
    services = get_services()
    if record["kind"] == "recording":
        task_id = services.jobs.submit("transcribe_recording", record["device_id"], {"file_id": file_id})
    data = {**record, "task_id": task_id}
    return JSONResponse({"code": 0, "msg": "", "data": data})


@router.get("/api/files")
async def files_list(request: Request) -> dict:
    device_id = request.query_params.get("device_id") or request.headers.get("x-device-id") or None
    kind = request.query_params.get("kind") or None
    try:
        limit = int(request.query_params.get("limit", "50"))
    except ValueError:
        limit = 50
    return {"code": 0, "msg": "", "data": devices.list_files(device_id=device_id, kind=kind, limit=limit)}


@router.get("/api/files/{file_id}")
async def file_detail(file_id: str) -> JSONResponse:
    record = devices.get_file(file_id, include_text=True)
    if not record:
        return _fail("文件不存在", status=404)
    return JSONResponse({"code": 0, "msg": "", "data": record})


@router.get("/api/files/{file_id}/download")
async def file_download(file_id: str) -> Response:
    record = devices.get_file(file_id)
    if not record:
        raise HTTPException(404, "file not found")
    path = Path(record["path"])
    if not path.exists():
        raise HTTPException(404, "file not found")
    return FileResponse(path, filename=record["name"], media_type=record.get("mime") or "application/octet-stream")


@router.delete("/api/files/{file_id}")
async def file_delete(file_id: str) -> JSONResponse:
    if not devices.delete_file(file_id):
        return _fail("文件不存在", status=404)
    return JSONResponse({"code": 0, "msg": ""})


# ------------------------------------------------------------------------ documents

@router.get("/api/documents")
async def documents_list(request: Request) -> dict:
    device_id = request.query_params.get("device_id") or None
    source = request.query_params.get("source") or None
    try:
        limit = int(request.query_params.get("limit", "30"))
    except ValueError:
        limit = 30
    return {"code": 0, "msg": "", "data": documents.list_documents(device_id=device_id, source=source, limit=limit)}


@router.post("/api/documents")
async def documents_create(request: Request) -> JSONResponse:
    body = await _read_json(request)
    device_id = _device_id(request, body)
    title = str(body.get("title", "")).strip()
    if not title:
        return _fail("缺少标题")
    blocks = body.get("blocks")
    if not isinstance(blocks, list):
        return _fail("blocks 必须是数组")
    doc = documents.create_document(
        device_id if device_id != "unknown" else "",
        str(body.get("source", "note") or "note"),
        title,
        blocks,
        meta=body.get("meta") if isinstance(body.get("meta"), dict) else {},
    )
    return JSONResponse({"code": 0, "msg": "", "data": doc})


@router.get("/api/documents/{doc_id}")
async def documents_get(doc_id: str) -> JSONResponse:
    doc = documents.get_document(doc_id)
    if not doc:
        return _fail("文档不存在", status=404)
    return JSONResponse({"code": 0, "msg": "", "data": doc})


@router.get("/api/documents/{doc_id}/export")
async def documents_export(doc_id: str, format: str = "md") -> Response:
    doc = documents.get_document(doc_id)
    if not doc:
        raise HTTPException(404, "document not found")
    data, media_type, ext = documents.export_document(doc, format)
    filename = f"{doc['title']}.{ext}"
    headers = {"Content-Disposition": f"attachment; filename*=UTF-8''{quote(filename)}"}
    return Response(content=data, media_type=media_type, headers=headers)


@router.delete("/api/documents/{doc_id}")
async def documents_delete(doc_id: str) -> JSONResponse:
    if not documents.delete_document(doc_id):
        return _fail("文档不存在", status=404)
    return JSONResponse({"code": 0, "msg": ""})


# ----------------------------------------------------------------------------- tasks

@router.get("/api/tasks")
async def tasks_list(request: Request) -> dict:
    device_id = request.query_params.get("device_id") or None
    try:
        limit = int(request.query_params.get("limit", "20"))
    except ValueError:
        limit = 20
    return {"code": 0, "msg": "", "data": jobs.list_tasks(device_id=device_id, limit=limit)}


@router.get("/api/tasks/{task_id}")
async def task_get(task_id: str) -> JSONResponse:
    task = jobs.get_task(task_id)
    if not task:
        return _fail("任务不存在", status=404)
    return JSONResponse({"code": 0, "msg": "", "data": task})

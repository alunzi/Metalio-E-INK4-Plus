"""WeRead service: account session, shelf cache, prepare queue and LRU caches.

Runs inside the existing ai-gateway process (no extra container).  Only one
book is prepared at a time to be polite to the upstream; chapter/image CPU work
and EPUB packing stay off the event loop where possible.
"""
from __future__ import annotations

import asyncio
import hashlib
import json
import logging
import os
import re
import secrets
import shutil
import time
from pathlib import Path
from typing import Any

from ..config import Settings, get_settings
from .client import (
    WeReadClient,
    WeReadError,
    WeReadPaused,
    WeReadSessionExpired,
    WeReadUnavailable,
    check_book_id,
)
from .protocol import QR_CONFIRM_URL

logger = logging.getLogger(__name__)

LOGIN_TTL_S = 240
_SESSION_ERR = "微信读书登录已失效，请重新扫码登录"
_INVALID_FILENAME_RE = re.compile(r'[\\/:*?"<>|\x00-\x1f]')
_BOOK_FILE_ID_RE = re.compile(r"_([A-Za-z0-9_-]+)$")


def _safe_filename_part(text: str, limit: int = 40) -> str:
    cleaned = _INVALID_FILENAME_RE.sub(" ", text or "")
    cleaned = " ".join(cleaned.split()).strip(" .")
    if len(cleaned) > limit:
        cleaned = cleaned[:limit].rstrip(" .")
    return cleaned or "未命名"


STORE_RANKINGS: list[dict[str, str]] = [
    {"id": "all", "title": "总榜", "short": "推荐"},
    {"id": "rising", "title": "飙升榜", "short": "飙升"},
    {"id": "newbook", "title": "新书榜", "short": "新书"},
    {"id": "newrating_publish", "title": "神作榜", "short": "神作"},
    {"id": "newrating_potential_publish", "title": "潜力榜", "short": "潜力"},
    {"id": "general_novel_rising", "title": "小说飙升", "short": "小说飙升"},
]
STORE_CATEGORIES: list[dict[str, str]] = [
    {"id": "100000", "title": "精品小说", "short": "小说"},
    {"id": "200000", "title": "历史", "short": "历史"},
    {"id": "300000", "title": "文学", "short": "文学"},
    {"id": "400000", "title": "艺术", "short": "艺术"},
    {"id": "500000", "title": "人物传记", "short": "传记"},
    {"id": "600000", "title": "哲学宗教", "short": "哲学"},
    {"id": "700000", "title": "计算机", "short": "计算机"},
    {"id": "800000", "title": "心理", "short": "心理"},
    {"id": "900000", "title": "社会文化", "short": "社科"},
    {"id": "1000000", "title": "个人成长", "short": "成长"},
    {"id": "1100000", "title": "经济理财", "short": "经济"},
]
STORE_TOP_IDS = ["all", "100000", "200000", "300000", "800000"]
STORE_CHANNELS = STORE_RANKINGS  # 兼容旧引用：首页旧版频道均为官方榜单
HOT_SEARCH_FALLBACK = ["三体", "活着", "百年孤独", "人类简史", "被讨厌的勇气", "置身事内", "认知觉醒", "明朝那些事儿", "白夜行", "平凡的世界"]
MOBILE_TOKEN_TTL_S = 900
STORE_TTL_S = 300


class WereadNotLoggedIn(WeReadSessionExpired):
    pass


def _mask_vid(vid: str) -> str:
    if not vid:
        return ""
    if len(vid) <= 4:
        return "****"
    return vid[:4] + "****" + vid[-2:]


class WereadService:
    def __init__(self, settings: Settings | None = None) -> None:
        self.settings = settings or get_settings()
        self.root = self.settings.data_dir / "weread"
        self.books_dir = self.root / "books"
        self.covers_dir = self.root / "covers"
        self.work_dir = self.root / "work"
        self.resume_dir = self.root / "resume"
        for folder in (self.books_dir, self.covers_dir, self.work_dir, self.resume_dir):
            folder.mkdir(parents=True, exist_ok=True)
        self.session_path = self.root / "session.json"
        self.state_path = self.root / "state.json"
        self.client = WeReadClient(self.session_path)
        self._state: dict[str, Any] = {"shelf": {"synced_at": 0, "vid": "", "books": []}, "prepared": {}}
        self._load_state()
        self._pending_logins: dict[str, float] = {}
        self._jobs: dict[str, dict[str, Any]] = {}
        self._store_cache: dict[str, tuple[float, Any]] = {}
        self._mobile_tokens: dict[str, float] = {}
        self._cover_urls: dict[str, str] = {}
        self._cover_prefetching: set[str] = set()
        self._cover_prefetch_tasks: set[asyncio.Task] = set()
        self._prepare_lock = asyncio.Lock()
        self._state_lock = asyncio.Lock()
        self._sync_lock = asyncio.Lock()
        self._background_tasks: set[asyncio.Task] = set()
        self._cleanup_work_dir()
        self._cleanup_resume_dir()

    # ------------------------------------------------------------------ storage
    def _load_state(self) -> None:
        try:
            raw = json.loads(self.state_path.read_text(encoding="utf-8"))
        except Exception:
            raw = {}
        if not isinstance(raw, dict):
            raw = {}
        shelf = raw.get("shelf") if isinstance(raw.get("shelf"), dict) else {}
        prepared = raw.get("prepared") if isinstance(raw.get("prepared"), dict) else {}
        self._state = {
            "shelf": {
                "synced_at": int(shelf.get("synced_at") or 0),
                "vid": str(shelf.get("vid") or ""),
                "books": shelf.get("books") if isinstance(shelf.get("books"), list) else [],
            },
            "prepared": {str(k): v for k, v in prepared.items() if isinstance(v, dict)},
        }
        # Drop prepared entries whose files vanished; migrate legacy <id>.epub to <title>_<id>.epub.
        for book_id in list(self._state["prepared"].keys()):
            meta = self._state["prepared"][book_id]
            path = self._find_book_path(book_id)
            if path is None:
                self._state["prepared"].pop(book_id, None)
                continue
            title = str(meta.get("title") or self._prepared_title(book_id) or "").strip()
            if title:
                target = self.books_dir / self._book_filename(book_id, title)
                if path != target:
                    try:
                        path.rename(target)
                        path = target
                    except OSError:
                        logger.warning("weread rename cache failed book=%s", book_id, exc_info=True)
            meta["filename"] = path.name

    def _save_state(self) -> None:
        self.root.mkdir(parents=True, exist_ok=True)
        tmp = self.state_path.with_name(self.state_path.name + ".tmp")
        data = json.dumps(self._state, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        with open(tmp, "wb") as fh:
            fh.write(data)
            fh.flush()
            os.fsync(fh.fileno())
        os.replace(tmp, self.state_path)

    def _cleanup_work_dir(self) -> None:
        try:
            for entry in self.work_dir.iterdir():
                if entry.is_dir():
                    for sub in entry.rglob("*"):
                        if sub.is_file():
                            sub.unlink(missing_ok=True)
                    for sub in sorted(entry.rglob("*"), reverse=True):
                        if sub.is_dir():
                            sub.rmdir()
                    entry.rmdir()
                else:
                    entry.unlink(missing_ok=True)
        except OSError:
            logger.warning("weread work dir cleanup failed", exc_info=True)

    def _resume_book_dir(self, book_id: str) -> Path:
        return self.resume_dir / book_id

    def _clear_resume(self, book_id: str) -> None:
        shutil.rmtree(self._resume_book_dir(book_id), ignore_errors=True)

    def _cleanup_resume_dir(self, max_age_s: float = 14 * 24 * 3600) -> None:
        """清理长期未更新的断点目录，避免失败任务长期占盘。"""
        cutoff = time.time() - max_age_s
        try:
            for entry in self.resume_dir.iterdir():
                if not entry.is_dir():
                    continue
                try:
                    newest = entry.stat().st_mtime
                    for sub in entry.rglob("*"):
                        try:
                            newest = max(newest, sub.stat().st_mtime)
                        except OSError:
                            pass
                except OSError:
                    continue
                if newest < cutoff:
                    shutil.rmtree(entry, ignore_errors=True)
        except OSError:
            logger.warning("weread resume dir cleanup failed", exc_info=True)

    def _prepared_title(self, book_id: str) -> str:
        meta = self._state.get("prepared", {}).get(book_id) or {}
        title = str(meta.get("title") or "").strip()
        if title:
            return title
        for book in self._state.get("shelf", {}).get("books") or []:
            if str(book.get("book_id") or "") == book_id:
                return str(book.get("title") or "").strip()
        return ""

    def _book_filename(self, book_id: str, title: str = "") -> str:
        return f"{_safe_filename_part(title or self._prepared_title(book_id))}_{book_id}.epub"

    def _find_book_path(self, book_id: str) -> Path | None:
        meta = self._state.get("prepared", {}).get(book_id) or {}
        name = str(meta.get("filename") or "").strip()
        if name:
            candidate = self.books_dir / name
            if candidate.is_file():
                return candidate
        legacy = self.books_dir / f"{book_id}.epub"
        if legacy.is_file():
            return legacy
        for candidate in sorted(self.books_dir.glob(f"*_{book_id}.epub")):
            if candidate.is_file():
                return candidate
        return None

    def _book_id_for_path(self, path: Path, prepared: dict[str, Any] | None = None) -> str:
        meta_map = prepared if prepared is not None else self._state.get("prepared", {})
        for book_id, meta in meta_map.items():
            if str((meta or {}).get("filename") or "") == path.name:
                return str(book_id)
        match = _BOOK_FILE_ID_RE.search(path.stem)
        if match:
            return match.group(1)
        return path.stem

    def _book_path(self, book_id: str) -> Path:
        existing = self._find_book_path(book_id)
        if existing is not None:
            return existing
        meta = self._state.get("prepared", {}).get(book_id) or {}
        name = str(meta.get("filename") or "").strip()
        if name.endswith(".epub"):
            return self.books_dir / name
        return self.books_dir / self._book_filename(book_id)

    def _cache_sizes(self) -> tuple[int, int, int]:
        books_bytes = 0
        books_count = 0
        for path in self.books_dir.glob("*.epub"):
            try:
                books_bytes += path.stat().st_size
                books_count += 1
            except OSError:
                pass
        covers_bytes = 0
        for path in self.covers_dir.glob("*"):
            try:
                if path.is_file():
                    covers_bytes += path.stat().st_size
            except OSError:
                pass
        return books_bytes, books_count, covers_bytes

    def cache_info(self) -> dict:
        books_bytes, books_count, covers_bytes = self._cache_sizes()
        return {
            "books_bytes": books_bytes,
            "books_count": books_count,
            "books_limit_mb": self.settings.weread_cache_max_mb,
            "covers_bytes": covers_bytes,
            "covers_limit_mb": self.settings.weread_cover_cache_max_mb,
        }

    def list_prepared(self) -> list[dict]:
        items: list[dict] = []
        for path in sorted(self.books_dir.glob("*.epub")):
            book_id = self._book_id_for_path(path)
            meta = self._state["prepared"].get(book_id) or {}
            try:
                size = path.stat().st_size
            except OSError:
                continue
            items.append(
                {
                    "book_id": book_id,
                    "title": meta.get("title") or self._prepared_title(book_id),
                    "filename": path.name,
                    "size": size,
                    "last_used": meta.get("last_used") or 0,
                }
            )
        return items

    def _enforce_book_cache(self, keep_book_id: str = "") -> None:
        limit_mb = self.settings.weread_cache_max_mb
        limit = max(0, limit_mb) * 1024 * 1024
        prepared = self._state["prepared"]
        # Ensure sizes are recorded for files without metadata.
        files: list[tuple[str, Path, int, float]] = []
        for path in self.books_dir.glob("*.epub"):
            book_id = self._book_id_for_path(path, prepared)
            try:
                size = path.stat().st_size
            except OSError:
                continue
            meta = prepared.get(book_id) or {}
            last_used = float(meta.get("last_used") or path.stat().st_mtime)
            try:
                size = int(meta.get("size") or size)
            except (TypeError, ValueError):
                pass
            files.append((book_id, path, size, last_used))
            if book_id not in prepared:
                prepared[book_id] = {
                    "size": size,
                    "sha256": "",
                    "title": "",
                    "author": "",
                    "filename": path.name,
                    "mtime": path.stat().st_mtime,
                    "last_used": last_used,
                }
            else:
                prepared[book_id]["filename"] = path.name
        total = sum(item[2] for item in files)
        files.sort(key=lambda item: item[3])
        changed = False
        for book_id, path, size, _ in files:
            if total <= limit and limit_mb > 0:
                break
            if limit_mb == 0 and total <= 0:
                break
            if book_id == keep_book_id:
                continue
            try:
                path.unlink(missing_ok=True)
            except OSError:
                continue
            prepared.pop(book_id, None)
            total -= size
            changed = True
        for stale in list(prepared.keys()):
            if not self._book_path(stale).is_file():
                prepared.pop(stale, None)
                changed = True
        if changed:
            self._save_state()

    def _enforce_cover_cache(self) -> None:
        limit = max(0, self.settings.weread_cover_cache_max_mb) * 1024 * 1024
        items: list[tuple[float, int, Path]] = []
        total = 0
        for path in self.covers_dir.glob("*"):
            try:
                st = path.stat()
            except OSError:
                continue
            if path.is_file():
                items.append((st.st_mtime, st.st_size, path))
                total += st.st_size
        if total <= limit:
            return
        items.sort(key=lambda x: x[0])
        for _, size, path in items:
            if total <= limit:
                break
            try:
                path.unlink(missing_ok=True)
                total -= size
            except OSError:
                pass

    async def start(self) -> None:
        for job in self._jobs.values():
            if job.get("state") in ("queued", "preparing"):
                job.update({"state": "failed", "message": "服务已重启，任务已取消", "updated_at": time.time()})

    async def stop(self) -> None:
        for task in list(self._background_tasks):
            task.cancel()
        for job in self._jobs.values():
            task = job.get("task")
            if task is not None and not task.done():
                task.cancel()
        await self.client.close()

    def _spawn(self, coro) -> asyncio.Task:
        task = asyncio.create_task(coro)
        self._background_tasks.add(task)
        task.add_done_callback(self._background_tasks.discard)
        return task

    # ------------------------------------------------------------------- status
    def logged_in(self) -> bool:
        return self.client.logged_in

    def status(self) -> dict:
        shelf = self._state["shelf"]
        active = None
        for book_id, job in self._jobs.items():
            if job.get("state") in ("queued", "preparing"):
                active = {"book_id": book_id, "state": job["state"], "progress": job.get("progress", 0.0)}
        pending = None
        now = time.time()
        for uid, created in list(self._pending_logins.items()):
            if now - created >= LOGIN_TTL_S:
                self._pending_logins.pop(uid, None)
        if self._pending_logins:
            uid, created = max(self._pending_logins.items(), key=lambda item: item[1])
            pending = {"uid": uid, "expires_in": int(LOGIN_TTL_S - (now - created))}
        return {
            "logged_in": self.client.logged_in,
            "account": _mask_vid(self.client.vid),
            "shelf_count": len(shelf.get("books") or []),
            "shelf_synced_at": int(shelf.get("synced_at") or 0),
            "shelf_ttl_s": self.settings.weread_shelf_ttl_s,
            "cache": self.cache_info(),
            "active_job": active,
            "pending_login": pending,
            "embed_images": self.settings.weread_embed_images,
            "max_images": self.settings.weread_max_images,
        }

    # -------------------------------------------------------------------- login
    async def login_start(self) -> dict:
        uid = (await self.client.fetch_login_uid()).strip()
        now = time.time()
        # 允许多个入口同时生成二维码（设备与 /weread 管理页互不覆盖）。
        for old_uid, created in list(self._pending_logins.items()):
            if now - created >= LOGIN_TTL_S:
                self._pending_logins.pop(old_uid, None)
        self._pending_logins[uid] = now
        logger.info("weread login started uid=%s", uid[:8] + "…")
        return {
            "uid": uid,
            "qr_url": QR_CONFIRM_URL.format(uid=uid),
            "expires_in": LOGIN_TTL_S,
            "interval": 2,
        }

    async def login_poll(self, uid: str) -> dict:
        uid = (uid or "").strip()
        created = self._pending_logins.get(uid)
        if created is None:
            return {"state": "expired", "message": "二维码已失效，请刷新"}
        age = time.time() - created
        if age > LOGIN_TTL_S:
            self._pending_logins.pop(uid, None)
            return {"state": "expired", "message": "二维码已过期，请刷新"}
        old_vid = self.client.vid
        try:
            info = await self.client.poll_login(uid)
        except WeReadError as exc:
            # Transient network/upstream error: keep polling until login timeout.
            logger.warning("weread login poll failed: %s", exc)
            return {"state": "waiting", "message": str(exc)}
        if info.get("succeed"):
            new_vid = self.client.vid or str(info.get("vid") or "")
            self._pending_logins.pop(uid, None)
            self.client.save_session()
            if not self._state["shelf"].get("vid") or self._state["shelf"].get("vid") != new_vid:
                # First login or account switch: drop previous account caches.
                await asyncio.to_thread(self._clear_book_cache_sync, "")
                self._state["shelf"] = {"synced_at": 0, "vid": new_vid, "books": []}
                self._save_state()
            self._spawn(self._sync_shelf_bg())
            return {"state": "confirmed", "account": _mask_vid(new_vid)}
        logic = str(info.get("logicCode") or "").lower()
        if "scan" in logic:
            return {"state": "scanned", "message": "已扫码，请在手机上确认"}
        if logic in ("login_timeout", "login_expired", "expired", "timeout") or "timeout" in logic or "expire" in logic:
            self._pending_logins.pop(uid, None)
            return {"state": "expired", "message": "二维码已过期，请刷新"}
        return {"state": "waiting", "message": info.get("logicCode") or ""}

    async def import_cookie(self, cookie_header: str) -> dict:
        if not cookie_header.strip():
            raise WeReadError("Cookie 不能为空")
        self._pending_logins.clear()
        old_cookies = dict(self.client._cookies)
        try:
            self.client.import_cookies(cookie_header)
            books = await self.client.verify_login()
        except Exception:
            self.client._cookies = old_cookies
            if old_cookies:
                self.client.save_session()
            raise
        new_vid = self.client.vid
        self.client.save_session()
        if self._state["shelf"].get("vid") != new_vid:
            await asyncio.to_thread(self._clear_book_cache_sync, "")
        async with self._state_lock:
            self._state["shelf"] = {"synced_at": int(time.time()), "vid": new_vid, "books": books}
            self._save_state()
        return {"logged_in": True, "account": _mask_vid(new_vid), "shelf_count": len(books)}

    async def logout(self) -> dict:
        self._pending_logins.clear()
        self.client.clear_session()
        await asyncio.to_thread(self._clear_book_cache_sync, "")
        async with self._state_lock:
            self._state["shelf"] = {"synced_at": 0, "vid": "", "books": []}
            self._save_state()
        return {"logged_in": False}

    # -------------------------------------------------------------------- shelf
    async def _sync_shelf_bg(self) -> None:
        try:
            await self.get_shelf(refresh=True)
        except Exception as exc:  # noqa: BLE001
            logger.info("weread background shelf sync failed: %s", exc)

    async def get_shelf(self, refresh: bool = False) -> dict:
        if not self.client.logged_in:
            raise WereadNotLoggedIn(_SESSION_ERR)
        shelf = self._state["shelf"]
        cached = shelf.get("books") if isinstance(shelf.get("books"), list) else []
        synced_at = int(shelf.get("synced_at") or 0)
        stale = time.time() - synced_at > max(30, self.settings.weread_shelf_ttl_s)
        from_cache = False
        warning = ""
        if refresh or stale or not cached:
            async with self._sync_lock:
                try:
                    books = await self.client.sync_shelf()
                    async with self._state_lock:
                        self._state["shelf"] = {
                            "synced_at": int(time.time()),
                            "vid": self.client.vid,
                            "books": books,
                        }
                        self._save_state()
                    cached = books
                    synced_at = int(time.time())
                except WeReadSessionExpired:
                    self.client.clear_session()
                    raise
                except WeReadError as exc:
                    if cached:
                        from_cache = True
                        warning = f"同步书架失败，显示缓存：{exc}"
                    else:
                        raise
        prepared = self._state["prepared"]
        items = []
        for book in cached:
            if not isinstance(book, dict):
                continue
            book_id = str(book.get("book_id") or "")
            meta = prepared.get(book_id) or {}
            path = self._book_path(book_id) if book_id else None
            ready = bool(path and path.is_file())
            if ready:
                try:
                    meta = {**meta, "size": path.stat().st_size, "sha256": meta.get("sha256") or ""}
                except OSError:
                    ready = False
            items.append(
                {
                    "book_id": book_id,
                    "title": book.get("title") or "",
                    "author": book.get("author") or "",
                    "cover": book.get("cover") or "",
                    "cover_path": f"/api/weread/books/{book_id}/cover" if book.get("cover") else "",
                    "read_update_time": int(book.get("read_update_time") or 0),
                    "prepared": ready,
                    "file_size": int(meta.get("size") or 0) if ready else 0,
                    "sha256": str(meta.get("sha256") or "") if ready else "",
                }
            )
        return {
            "synced_at": synced_at,
            "from_cache": from_cache,
            "warning": warning,
            "books": items,
        }

    async def get_detail(self, book_id: str) -> dict:
        book_id = check_book_id(book_id)
        if not self.client.logged_in:
            raise WereadNotLoggedIn(_SESSION_ERR)
        try:
            detail = await self.client.book_info(book_id)
        except WeReadSessionExpired:
            self.client.clear_session()
            raise
        for book in self._state["shelf"].get("books") or []:
            if book.get("book_id") == book_id:
                detail.setdefault("cover", book.get("cover") or "")
                detail["title"] = detail.get("title") or book.get("title") or ""
                detail["author"] = detail.get("author") or book.get("author") or ""
                break
        detail["prepared"] = self._book_path(book_id).is_file()
        detail["status"] = self.get_book_status(book_id)
        return detail

    # ------------------------------------------------------------------ prepare
    def get_book_status(self, book_id: str) -> dict:
        book_id = (book_id or "").strip()
        prepared = self._state["prepared"].get(book_id) or {}
        path = self._book_path(book_id) if book_id else None
        exists = bool(path and path.is_file())
        job = self._jobs.get(book_id)
        base: dict[str, Any] = {
            "book_id": book_id,
            "prepared": exists,
            "size": 0,
            "sha256": "",
            "progress": 0.0,
            "message": "",
        }
        if exists and path is not None:
            try:
                st = path.stat()
                base.update(
                    {
                        "size": st.st_size,
                        "sha256": str(prepared.get("sha256") or ""),
                        "title": prepared.get("title") or "",
                        "author": prepared.get("author") or "",
                    }
                )
            except OSError:
                exists = False
                base["prepared"] = False
        if job and job.get("state") in ("queued", "preparing", "paused"):
            return {
                **base,
                "state": job["state"],
                "progress": float(job.get("progress") or 0.0),
                "message": job.get("message") or ("已暂停" if job["state"] == "paused" else "准备中"),
                "pause_requested": bool(job.get("pause_requested")),
            }
        if exists:
            return {**base, "state": "ready", "progress": 1.0, "message": "已完成"}
        if job and job.get("state") == "failed":
            return {
                **base,
                "state": "failed",
                "progress": float(job.get("progress") or 0.0),
                "message": job.get("message") or "准备失败",
            }
        return {**base, "state": "idle", "progress": 0.0, "message": ""}

    async def request_prepare(self, book_id: str, force: bool = False) -> dict:
        book_id = check_book_id(book_id)
        if not self.client.logged_in:
            raise WereadNotLoggedIn(_SESSION_ERR)
        job = self._jobs.get(book_id)
        if job and job.get("state") in ("queued", "preparing"):
            return self.get_book_status(book_id)
        path = self._book_path(book_id)
        if path.is_file() and not force:
            async with self._state_lock:
                meta = self._state["prepared"].setdefault(book_id, {})
                meta["last_used"] = time.time()
                meta.setdefault("size", path.stat().st_size)
                self._save_state()
            return self.get_book_status(book_id)
        if force and path.is_file():
            try:
                path.unlink()
            except OSError:
                pass
        new_job: dict[str, Any] = {
            "state": "queued",
            "progress": 0.0,
            "message": "排队中",
            "pause_requested": False,
            "created_at": time.time(),
            "updated_at": time.time(),
        }
        self._jobs[book_id] = new_job
        task = asyncio.create_task(self._prepare_job(book_id))
        new_job["task"] = task
        return self.get_book_status(book_id)

    def pause_book(self, book_id: str) -> dict:
        """Request pause for a queued/preparing job; stays in current chapter then pauses."""
        book_id = check_book_id(book_id)
        job = self._jobs.get(book_id)
        if job is not None and job.get("state") in ("queued", "preparing"):
            self._set_job(book_id, pause_requested=True, message="正在暂停")
        return self.get_book_status(book_id)

    def _set_job(self, book_id: str, **fields: Any) -> None:
        job = self._jobs.get(book_id)
        if job is None:
            return
        job.update(fields)
        job["updated_at"] = time.time()

    async def _prepare_job(self, book_id: str) -> None:
        async with self._prepare_lock:
            job = self._jobs.get(book_id)
            if job is None:
                return
            if job.get("pause_requested"):
                self._set_job(book_id, state="paused", pause_requested=False, message="已暂停")
                return
            self._set_job(book_id, state="preparing", progress=0.02, message="准备下载")
            work_path = self.work_dir / f"{book_id}.epub"
            final_path = self._book_path(book_id)

            def on_progress(value: float, message: str) -> None:
                self._set_job(book_id, progress=float(value), message=message)

            try:
                result = await self.client.prepare_book(
                    book_id,
                    work_path,
                    embed_images=self.settings.weread_embed_images,
                    max_images=self.settings.weread_max_images,
                    chapter_delay_ms=self.settings.weread_chapter_delay_ms,
                    progress=on_progress,
                    resume_dir=self._resume_book_dir(book_id),
                    should_pause=lambda: bool((self._jobs.get(book_id) or {}).get("pause_requested")),
                )
                if not work_path.is_file():
                    raise WeReadError("生成文件失败")
                final_path = self.books_dir / self._book_filename(book_id, str(result.get("title") or ""))
                # 清理同一本书旧命名文件（旧的 <id>.epub 或无书名命名），避免缓存目录出现重复项。
                for old in set(self.books_dir.glob(f"*_{book_id}.epub")) | {self.books_dir / f"{book_id}.epub"}:
                    if old != final_path and old.is_file():
                        try:
                            old.unlink()
                        except OSError:
                            pass
                async with self._state_lock:
                    os.replace(work_path, final_path)
                    st = final_path.stat()
                    self._state["prepared"][book_id] = {
                        "size": st.st_size,
                        "sha256": result.get("sha256") or "",
                        "title": result.get("title") or "",
                        "author": result.get("author") or "",
                        "filename": final_path.name,
                        "mtime": st.st_mtime,
                        "last_used": time.time(),
                        "mode": result.get("mode") or "",
                        "chapters": result.get("chapters") or 0,
                        "images": result.get("images") or 0,
                    }
                    self._save_state()
                await asyncio.to_thread(self._enforce_book_cache, book_id)
                await asyncio.to_thread(self._clear_resume, book_id)
                self._set_job(book_id, state="ready", progress=1.0, message="已完成")
                logger.info(
                    "weread prepare done book=%s bytes=%s chapters=%s images=%s mode=%s",
                    book_id, result.get("size"), result.get("chapters"), result.get("images"), result.get("mode"),
                )
            except WeReadPaused:
                self._set_job(book_id, state="paused", pause_requested=False, message="已暂停")
                logger.info("weread prepare paused book=%s progress=%s", book_id, self._jobs.get(book_id, {}).get("progress"))
            except asyncio.CancelledError:
                self._set_job(book_id, state="failed", message="任务已取消")
                raise
            except WeReadSessionExpired as exc:
                self.client.clear_session()
                self._set_job(book_id, state="failed", message=str(exc) or _SESSION_ERR)
                logger.warning("weread prepare session expired book=%s", book_id)
            except WeReadUnavailable as exc:
                self._set_job(book_id, state="failed", message=str(exc))
                logger.warning("weread prepare unavailable book=%s: %s", book_id, exc)
            except WeReadError as exc:
                self._set_job(book_id, state="failed", message=str(exc))
                logger.warning("weread prepare failed book=%s: %s", book_id, exc)
            except Exception as exc:  # noqa: BLE001
                logger.exception("weread prepare crashed book=%s", book_id)
                self._set_job(book_id, state="failed", message=f"准备失败：{exc}")
            finally:
                try:
                    work_path.unlink(missing_ok=True)
                except OSError:
                    pass

    def book_file(self, book_id: str) -> Path:
        book_id = check_book_id(book_id)
        path = self._book_path(book_id)
        if not path.is_file():
            raise FileNotFoundError(book_id)
        # Touch access for LRU; record last_used.
        now = time.time()
        try:
            os.utime(path, (now, now))
        except OSError:
            pass
        prepared = self._state["prepared"].get(book_id)
        if prepared is not None:
            prepared["last_used"] = now
        return path

    async def remove_book_cache(self, book_id: str) -> bool:
        book_id = check_book_id(book_id)
        paths = set(self.books_dir.glob(f"*_{book_id}.epub")) | {self.books_dir / f"{book_id}.epub"}
        existed = False
        for path in paths:
            if path.is_file():
                existed = True
                try:
                    path.unlink(missing_ok=True)
                except OSError:
                    pass
        self._state["prepared"].pop(book_id, None)
        job = self._jobs.get(book_id)
        if job is not None:
            task = job.get("task")
            if job.get("state") in ("queued", "preparing") and task is not None and not task.done():
                task.cancel()
                try:
                    await task
                except (asyncio.CancelledError, Exception):
                    pass
            self._jobs.pop(book_id, None)
        await asyncio.to_thread(self._clear_resume, book_id)
        self._save_state()
        return existed

    def _clear_book_cache_sync(self, keep_book_id: str) -> None:
        self._state["prepared"] = {}
        try:
            keep_path = self._find_book_path(keep_book_id) if keep_book_id else None
            for path in self.books_dir.glob("*.epub"):
                if keep_path is not None and path == keep_path:
                    continue
                path.unlink(missing_ok=True)
            for path in self.work_dir.glob("*"):
                if path.is_file():
                    path.unlink(missing_ok=True)
            for entry in self.resume_dir.iterdir():
                if keep_book_id and entry.name == keep_book_id:
                    continue
                if entry.is_dir():
                    shutil.rmtree(entry, ignore_errors=True)
                else:
                    entry.unlink(missing_ok=True)
        except OSError:
            logger.warning("weread cache clear failed", exc_info=True)
        for job in list(self._jobs.items()):
            book_id, state = job
            if state.get("state") in ("queued", "preparing", "paused"):
                task = state.get("task")
                if task is not None and not task.done():
                    task.cancel()
                state.update({"state": "failed", "message": "缓存已清理"})

    async def clear_cache(self, include_covers: bool = True) -> dict:
        await asyncio.to_thread(self._clear_book_cache_sync, "")
        if include_covers:
            try:
                for path in self.covers_dir.glob("*"):
                    if path.is_file():
                        path.unlink(missing_ok=True)
            except OSError:
                pass
        async with self._state_lock:
            self._save_state()
        return self.cache_info()

    # -------------------------------------------------------------------- store
    def _store_cache_get(self, key: str) -> Any:
        entry = self._store_cache.get(key)
        if not isinstance(entry, tuple) or len(entry) != 2:
            return None
        expires, value = entry
        if time.time() >= float(expires):
            self._store_cache.pop(key, None)
            return None
        return value

    def _store_cache_put(self, key: str, value: Any) -> None:
        if len(self._store_cache) >= 64:
            now = time.time()
            for stale in [k for k, (exp, _v) in self._store_cache.items() if float(exp) <= now]:
                self._store_cache.pop(stale, None)
            if len(self._store_cache) >= 64:
                self._store_cache.clear()
        self._store_cache[key] = (time.time() + STORE_TTL_S, value)

    def store_channels(self) -> dict[str, list[dict[str, str]]]:
        index = {ch["id"]: ch for ch in STORE_RANKINGS + STORE_CATEGORIES}
        top = [dict(index[cid]) for cid in STORE_TOP_IDS if cid in index]
        return {
            "channels": top,
            "rankings": [dict(ch) for ch in STORE_RANKINGS],
            "categories": [dict(ch) for ch in STORE_CATEGORIES],
        }

    async def store_hot_words(self) -> dict:
        cached = self._store_cache_get("hot_words")
        if cached is None:
            words: list[str] = []
            try:
                data = await self.client.store_list("hot_search", 0)
                for book in data.get("books") or []:
                    title = str(book.get("title") or "").strip()
                    short = re.split(r"[（(：:·\s]", title, 1)[0].strip()
                    if 1 < len(short) <= 14 and short not in words:
                        words.append(short)
                    if len(words) >= 10:
                        break
            except Exception as exc:  # noqa: BLE001
                logger.info("weread hot words fallback: %s", exc)
            if len(words) < 6:
                words = list(HOT_SEARCH_FALLBACK)
            cached = words
            self._store_cache_put("hot_words", cached)
        return {"words": list(cached)}

    def _remember_cover_urls(self, books: list[dict]) -> None:
        for book in books:
            if not isinstance(book, dict):
                continue
            book_id = str(book.get("book_id") or "").strip()
            url = str(book.get("cover") or "").strip()
            if book_id and url:
                self._cover_urls[book_id] = url
        if len(self._cover_urls) > 2000:
            recent = list(self._cover_urls.items())[-1000:]
            self._cover_urls = dict(recent)

    def _schedule_cover_prefetch(self, books: list[dict], limit: int = 8) -> None:
        """书城列表/搜索返回后后台预热封面，固件随后请求时直接命中缓存。"""
        if not hasattr(self.client, "fetch_cover"):
            return
        scheduled = 0
        for book in books:
            if scheduled >= limit:
                break
            if not isinstance(book, dict):
                continue
            book_id = str(book.get("book_id") or "").strip()
            url = str(book.get("cover") or "").strip()
            if not book_id or not url or book_id in self._cover_prefetching:
                continue
            try:
                self.cover_file(book_id)
                continue
            except Exception:
                pass
            self._cover_urls[book_id] = url
            self._cover_prefetching.add(book_id)
            task = asyncio.create_task(self._prefetch_cover(book_id, url))
            self._cover_prefetch_tasks.add(task)
            task.add_done_callback(self._cover_prefetch_tasks.discard)
            scheduled += 1

    async def _prefetch_cover(self, book_id: str, url: str) -> None:
        try:
            fetched = await self.client.fetch_cover(url)
            if not fetched:
                return
            data, ext = fetched
            path = self.covers_dir / f"{book_id}.{ext}"
            tmp = path.with_name(path.name + ".tmp")
            tmp.write_bytes(data)
            os.replace(tmp, path)
            await asyncio.to_thread(self._enforce_cover_cache)
        except asyncio.CancelledError:
            raise
        except Exception as exc:  # noqa: BLE001
            logger.debug("weread cover prefetch failed book=%s: %s", book_id, exc)
        finally:
            self._cover_prefetching.discard(book_id)

    def _store_decorate(self, books: list[dict]) -> list[dict]:
        self._remember_cover_urls(books)
        shelf_ids = {
            str(book.get("book_id"))
            for book in (self._state["shelf"].get("books") or [])
            if isinstance(book, dict) and book.get("book_id")
        }
        decorated: list[dict] = []
        for book in books:
            if not isinstance(book, dict):
                continue
            item = dict(book)
            item["in_shelf"] = str(item.get("book_id") or "") in shelf_ids
            decorated.append(item)
        return decorated

    async def store_search(self, keyword: str) -> dict:
        keyword = (keyword or "").strip()[:60]
        if not keyword:
            raise WeReadError("请输入搜索关键词")
        cache_key = f"search:{keyword}"
        cached = self._store_cache_get(cache_key)
        if cached is None:
            cached = await self.client.store_search(keyword)
            self._store_cache_put(cache_key, cached)
        books = self._store_decorate(list(cached))
        self._schedule_cover_prefetch(books)
        return {"keyword": keyword, "books": books}

    async def store_list(self, channel: str = "all", max_index: int = 0) -> dict:
        channel = re.sub(r"[^a-z0-9_]", "", (channel or "all").lower())[:48] or "all"
        try:
            max_index = int(max_index)
        except (TypeError, ValueError):
            max_index = 0
        max_index = max(0, min(max_index, 480))
        cache_key = f"list:{channel}:{max_index}"
        cached = self._store_cache_get(cache_key)
        if cached is None:
            cached = await self.client.store_list(channel, max_index)
            self._store_cache_put(cache_key, cached)
        result = dict(cached)
        books = self._store_decorate(list(cached.get("books") or []))
        result["books"] = books
        self._schedule_cover_prefetch(books)
        return result

    async def add_to_shelf(self, book_id: str) -> dict:
        if not self.client.logged_in:
            raise WereadNotLoggedIn(_SESSION_ERR)
        book_id = check_book_id(book_id)
        await self.client.add_to_shelf(book_id)
        meta: dict[str, Any] = {}
        try:
            meta = await self.client.book_info(book_id)
        except Exception as exc:  # noqa: BLE001
            logger.warning("weread add_to_shelf book_info failed book=%s: %s", book_id, exc)
        async with self._state_lock:
            shelf = self._state["shelf"]
            books = shelf.get("books") if isinstance(shelf.get("books"), list) else []
            if not any(isinstance(b, dict) and str(b.get("book_id")) == book_id for b in books):
                books.insert(
                    0,
                    {
                        "book_id": book_id,
                        "title": str(meta.get("title") or f"书籍 {book_id}").strip() or f"书籍 {book_id}",
                        "author": str(meta.get("author") or "").strip(),
                        "cover": str(meta.get("cover") or "").strip(),
                        "read_update_time": int(time.time()),
                    },
                )
                shelf["books"] = books
                self._save_state()
        self._store_cache.clear()
        return {
            "added": True,
            "book_id": book_id,
            "title": str(meta.get("title") or "").strip(),
            "author": str(meta.get("author") or "").strip(),
            "cover": str(meta.get("cover") or "").strip(),
        }

    def issue_mobile_token(self) -> str:
        now = time.time()
        for key in [k for k, exp in self._mobile_tokens.items() if exp <= now]:
            self._mobile_tokens.pop(key, None)
        token = secrets.token_urlsafe(12)
        self._mobile_tokens[token] = now + MOBILE_TOKEN_TTL_S
        return token

    def mobile_token_valid(self, token: str) -> bool:
        exp = self._mobile_tokens.get(token)
        if not exp or exp <= time.time():
            self._mobile_tokens.pop(token, None)
            return False
        return True

    def _require_mobile_token(self, token: str) -> None:
        if not self.mobile_token_valid(token):
            raise WeReadError("二维码已过期，请在设备上重新打开")

    async def mobile_search(self, token: str, keyword: str) -> dict:
        self._require_mobile_token(token)
        return await self.store_search(keyword)

    async def mobile_add_to_shelf(self, token: str, book_id: str) -> dict:
        self._require_mobile_token(token)
        return await self.add_to_shelf(book_id)

    # ------------------------------------------------------------------- covers
    def cover_file(self, book_id: str) -> Path:
        book_id = check_book_id(book_id)
        for ext in ("jpg", "png"):
            path = self.covers_dir / f"{book_id}.{ext}"
            if path.is_file():
                try:
                    now = time.time()
                    os.utime(path, (now, now))
                except OSError:
                    pass
                return path
        raise FileNotFoundError(book_id)

    async def ensure_cover(self, book_id: str) -> Path:
        book_id = check_book_id(book_id)
        try:
            return self.cover_file(book_id)
        except FileNotFoundError:
            pass
        if not self.client.logged_in:
            raise WereadNotLoggedIn(_SESSION_ERR)
        url = self._cover_urls.get(book_id, "")
        if not url:
            for book in self._state["shelf"].get("books") or []:
                if book.get("book_id") == book_id:
                    url = str(book.get("cover") or "")
                    break
        if not url:
            try:
                detail = await self.client.book_info(book_id)
                url = detail.get("cover") or ""
            except WeReadSessionExpired:
                self.client.clear_session()
                raise
            if url:
                self._cover_urls[book_id] = url
        if not url:
            raise FileNotFoundError(book_id)
        fetched = await self.client.fetch_cover(url)
        if fetched is None:
            raise FileNotFoundError(book_id)
        data, ext = fetched
        path = self.covers_dir / f"{book_id}.{ext}"
        tmp = path.with_name(path.name + ".tmp")
        with open(tmp, "wb") as fh:
            fh.write(data)
        os.replace(tmp, path)
        await asyncio.to_thread(self._enforce_cover_cache)
        return path


_service: WereadService | None = None


def get_weread_service() -> WereadService:
    global _service
    if _service is None:
        _service = WereadService()
    return _service


async def start_weread_service() -> None:
    await get_weread_service().start()


async def stop_weread_service() -> None:
    global _service
    if _service is not None:
        await _service.stop()

"""Async WeRead web client: login, shelf, TOC, chapters, images, book prepare."""
from __future__ import annotations

import asyncio
import hashlib
import json
import logging
import os
import re
import shutil
import time
from pathlib import Path
from typing import Any, Callable

import httpx

from . import protocol
from .epub import Chapter as EpubChapter
from .epub import EpubBook, ImageAsset, build_epub
from .xhtml import sanitize_chapter, strip_missing_images

logger = logging.getLogger(__name__)

ProgressFn = Callable[[float, str], None]


class WeReadError(Exception):
    """Generic upstream/protocol failure."""


class WeReadSessionExpired(WeReadError):
    """Cookie session missing/expired; user must scan the QR code again."""


class WeReadUnavailable(WeReadError):
    """Book/chapter not accessible for this account (preview only / restricted)."""


class WeReadIntegrityError(WeReadError):
    """Shard validation or decoding failed."""


class WeReadPaused(WeReadError):
    """Preparation stopped on request; checkpoints are kept for resume."""


_SAFE_BOOK_ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,64}$")
_ALLOWED_TAG_RE = re.compile(rb"<\s*([A-Za-z][A-Za-z0-9]*)")
_ALLOWED_XHTML_TAGS = {
    b"p", b"div", b"section", b"article", b"h1", b"h2", b"h3", b"h4", b"h5", b"h6",
    b"blockquote", b"ul", b"ol", b"li", b"strong", b"b", b"em", b"i", b"br", b"hr",
    b"span", b"img",
}


def check_book_id(book_id: str) -> str:
    value = (book_id or "").strip()
    if not _SAFE_BOOK_ID_RE.match(value):
        raise WeReadError("书籍 ID 不合法")
    return value


def _has_allowed_xhtml_tag(data: bytes) -> bool:
    for match in _ALLOWED_TAG_RE.finditer(data[:65536]):
        if match.group(1).lower() in _ALLOWED_XHTML_TAGS:
            return True
    return False


def _image_magic(data: bytes) -> str | None:
    if len(data) >= 3 and data[:3] == b"\xff\xd8\xff":
        return "jpg"
    if len(data) >= 8 and data[:8] == b"\x89PNG\r\n\x1a\n":
        return "png"
    return None


def _atomic_write(path: Path, data: bytes, mode: int | None = None) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    with open(tmp, "wb") as fh:
        fh.write(data)
        fh.flush()
        os.fsync(fh.fileno())
    if mode is not None:
        try:
            os.chmod(tmp, mode)
        except OSError:
            pass
    os.replace(tmp, path)


_RESUME_VERSION = 1


def _resume_reset(resume_dir: Path) -> None:
    shutil.rmtree(resume_dir, ignore_errors=True)
    (resume_dir / "chapters").mkdir(parents=True, exist_ok=True)
    (resume_dir / "images").mkdir(parents=True, exist_ok=True)


def _resume_load(
    resume_dir: Path,
    book_id: str,
    fingerprint: str,
    chapters: list[dict],
) -> tuple[int, list[EpubChapter], list[ImageAsset], dict[str, list[dict]]]:
    """Load a contiguous completed prefix from resume_dir; returns empty on mismatch/corruption."""
    empty: tuple[int, list[EpubChapter], list[ImageAsset], dict[str, list[dict]]] = (0, [], [], {})
    meta_path = resume_dir / "checkpoint.json"
    try:
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
    except Exception:
        return empty
    if not isinstance(meta, dict):
        return empty
    if meta.get("version") != _RESUME_VERSION or meta.get("book_id") != book_id:
        return empty
    if meta.get("toc_fingerprint") != fingerprint:
        return empty
    try:
        completed = max(0, int(meta.get("completed") or 0))
    except (TypeError, ValueError):
        return empty
    completed = min(completed, len(chapters))
    images_map = meta.get("images") if isinstance(meta.get("images"), dict) else {}
    epub_chapters: list[EpubChapter] = []
    assets: list[ImageAsset] = []
    kept_images: dict[str, list[dict]] = {}
    for index in range(completed):
        xhtml_path = resume_dir / "chapters" / f"{index:04d}.xhtml"
        if not xhtml_path.is_file():
            break
        chapter_assets: list[ImageAsset] = []
        kept_entries: list[dict] = []
        ok = True
        raw_entries = images_map.get(str(index)) or []
        if not isinstance(raw_entries, list):
            raw_entries = []
        for entry in raw_entries:
            if not isinstance(entry, dict):
                continue
            rel = str(entry.get("file") or "").strip()
            href = str(entry.get("href") or "").strip()
            if not rel or not href:
                continue
            image_path = resume_dir / rel
            if not image_path.is_file():
                ok = False
                break
            try:
                data = image_path.read_bytes()
            except OSError:
                ok = False
                break
            media = str(entry.get("media_type") or "image/jpeg")
            chapter_assets.append(ImageAsset(href=href, data=data, media_type=media))
            kept_entries.append({"href": href, "file": rel, "media_type": media})
        if not ok:
            break
        try:
            xhtml = xhtml_path.read_bytes()
        except OSError:
            break
        epub_chapters.append(EpubChapter(title=chapters[index].get("title") or f"第 {index + 1} 章", xhtml=xhtml))
        assets.extend(chapter_assets)
        kept_images[str(index)] = kept_entries
    return len(epub_chapters), epub_chapters, assets, kept_images


class WeReadClient:
    """One account session against weread.qq.com.

    Cookies are kept in a JSON file under the module data directory so the
    gateway can survive restarts without the device ever seeing credentials.
    """

    def __init__(self, session_path: Path, *, timeout: float = 30.0) -> None:
        self.session_path = Path(session_path)
        self.timeout = timeout
        self._cookies: dict[str, str] = {}
        self._client: httpx.AsyncClient | None = None
        self._pace_lock: asyncio.Lock | None = None
        self._last_request_at = 0.0
        self._min_request_interval = 0.35  # 自动请求节流：避免触发上游频控导致章节/详情间歇失败
        self._max_request_interval = 1.0
        self._rate_limit_until = 0.0  # 命中限流后的全局冷却截止时间（monotonic）
        self._rate_limit_streak = 0
        self._base_cooldown_s = 25.0
        self._max_cooldown_s = 180.0
        self._load_session()

    # ------------------------------------------------------------------ session
    def _load_session(self) -> None:
        try:
            raw = json.loads(self.session_path.read_text(encoding="utf-8"))
        except Exception:
            raw = {}
        cookies = raw.get("cookies") if isinstance(raw, dict) else None
        if isinstance(cookies, dict):
            self._cookies = {str(k): str(v) for k, v in cookies.items() if v is not None}

    def save_session(self) -> None:
        payload = {"cookies": self._cookies, "saved_at": int(time.time())}
        _atomic_write(
            self.session_path,
            json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8"),
            mode=0o600,
        )

    @property
    def vid(self) -> str:
        return self._cookies.get("wr_vid", "")

    @property
    def logged_in(self) -> bool:
        return bool(self._cookies.get("wr_vid") and self._cookies.get("wr_skey"))

    def import_cookies(self, cookie_header: str) -> None:
        cookies: dict[str, str] = {}
        for part in (cookie_header or "").split(";"):
            if "=" not in part:
                continue
            name, value = part.split("=", 1)
            name, value = name.strip(), value.strip()
            if name and name not in ("Path", "Expires", "Domain"):
                cookies[name] = value
        if not cookies.get("wr_vid") or not cookies.get("wr_skey"):
            raise WeReadError("Cookie 必须包含 wr_vid 和 wr_skey")
        self._cookies = cookies

    def clear_session(self) -> None:
        self._cookies = {}
        try:
            self.session_path.unlink()
        except OSError:
            pass

    def session_error_kind(self, exc: Exception) -> bool:
        return isinstance(exc, WeReadSessionExpired)

    async def _http(self) -> httpx.AsyncClient:
        if self._client is None or self._client.is_closed:
            self._client = httpx.AsyncClient(
                timeout=httpx.Timeout(self.timeout, connect=15.0),
                follow_redirects=False,
                headers={"User-Agent": protocol.USER_AGENT},
            )
        return self._client

    async def close(self) -> None:
        if self._client is not None and not self._client.is_closed:
            await self._client.aclose()
        self._client = None

    # ------------------------------------------------------------------ requests
    def _cookie_header(self) -> str:
        return "; ".join(f"{k}={v}" for k, v in self._cookies.items())

    def _absorb_cookies(self, resp: httpx.Response) -> None:
        changed = False
        try:
            headers = resp.headers.get_list("set-cookie")
        except Exception:
            headers = []
        for raw in headers:
            first = raw.split(";", 1)[0]
            if "=" not in first:
                continue
            name, value = first.split("=", 1)
            name, value = name.strip(), value.strip()
            if not name or not re.fullmatch(r"[A-Za-z0-9_.-]+", name):
                continue
            if value == "":
                if name in self._cookies:
                    self._cookies.pop(name, None)
                    changed = True
            else:
                if self._cookies.get(name) != value:
                    self._cookies[name] = value
                    changed = True
        if changed and any(k.startswith("wr_") for k in self._cookies):
            self.save_session()

    async def _pace(self) -> None:
        if self._pace_lock is None:
            self._pace_lock = asyncio.Lock()
        async with self._pace_lock:
            now = time.monotonic()
            wait_until = max(self._rate_limit_until, self._last_request_at + self._min_request_interval)
            wait = wait_until - now
            if wait > 0:
                await asyncio.sleep(wait)
            self._last_request_at = time.monotonic()

    async def _request(
        self,
        method: str,
        path_or_url: str,
        *,
        body: bytes | None = None,
        headers: dict[str, str] | None = None,
        auth: bool = True,
        timeout: float | None = None,
        follow_redirects: bool = False,
    ) -> httpx.Response:
        url = path_or_url if path_or_url.startswith("http") else protocol.HOST + path_or_url
        if url.startswith(protocol.HOST):
            await self._pace()
        req_headers = {
            "Accept": "application/json, text/plain, */*",
            "Origin": protocol.HOST,
            "Referer": protocol.HOST + "/",
        }
        if headers:
            req_headers.update(headers)
        if auth and self._cookies:
            req_headers["Cookie"] = self._cookie_header()
        client = await self._http()
        try:
            resp = await client.request(
                method,
                url,
                content=body,
                headers=req_headers,
                timeout=timeout or self.timeout,
                follow_redirects=follow_redirects,
            )
        except httpx.HTTPError as exc:
            raise WeReadError(f"连接微信读书失败：{exc.__class__.__name__}") from exc
        self._absorb_cookies(resp)
        if url.startswith(protocol.HOST) and self._rate_limited_response(resp):
            self._note_rate_limited(resp)
        return resp

    @staticmethod
    def _json(resp: httpx.Response) -> dict:
        try:
            doc = resp.json()
        except Exception as exc:
            raise WeReadError("微信读书返回了无法解析的数据") from exc
        return doc if isinstance(doc, dict) else {}

    @staticmethod
    def _errcode(doc: dict) -> int:
        for key in ("errcode", "errCode", "errorCode", "error_code"):
            value = doc.get(key)
            if isinstance(value, (int, float)):
                return int(value)
        return 0

    def _rate_limited_response(self, resp: httpx.Response) -> bool:
        if resp.status_code == 429:
            return True
        if resp.content[:1] != b"{" or len(resp.content) > 2048:
            return False
        try:
            doc = resp.json()
        except Exception:
            return False
        if not isinstance(doc, dict):
            return False
        if self._errcode(doc) == -10102:
            return True
        message = str(doc.get("errmsg") or doc.get("errMsg") or "").lower()
        return "rate limit" in message

    def _note_rate_limited(self, resp: httpx.Response) -> None:
        self._rate_limit_streak += 1
        retry_after = 0.0
        try:
            retry_after = float(resp.headers.get("retry-after") or 0)
        except (TypeError, ValueError):
            retry_after = 0.0
        if retry_after > 0:
            delay = min(self._max_cooldown_s, retry_after)
        else:
            delay = min(self._max_cooldown_s, self._base_cooldown_s * (2 ** (self._rate_limit_streak - 1)))
        until = time.monotonic() + delay
        if until > self._rate_limit_until:
            self._rate_limit_until = until
        # 命中原生限流后永久放慢本会话的请求节奏，避免刚恢复又撞线。
        self._min_request_interval = min(self._max_request_interval, self._min_request_interval * 1.5)
        logger.warning(
            "weread rate limited; cooling down %.1fs interval=%.2fs streak=%d",
            delay,
            self._min_request_interval,
            self._rate_limit_streak,
        )

    def _note_request_success(self) -> None:
        self._rate_limit_streak = 0

    def _is_session_expired(self, resp: httpx.Response) -> bool:
        if resp.status_code == 401:
            return True
        if resp.content[:1] == b"{":
            try:
                doc = resp.json()
            except Exception:
                return False
            return isinstance(doc, dict) and self._errcode(doc) == -2012
        return False

    async def renew(self) -> bool:
        if not self._cookies.get("wr_rt"):
            return False
        body = b'{"rq":"%2Fweb%2Fbook%2Fread","ql":false}'
        try:
            resp = await self._request(
                "POST",
                "/web/login/renewal",
                body=body,
                headers={"Content-Type": "application/json;charset=UTF-8"},
            )
        except WeReadError:
            return False
        if resp.status_code in (401, 403):
            return False
        try:
            doc = self._json(resp)
        except WeReadError:
            return False
        if resp.status_code != 200 or self._errcode(doc) != 0:
            return False
        if doc.get("succeed") is False or doc.get("success") is False:
            return False
        self.save_session()
        return self.logged_in

    async def _auth_request(self, method: str, path: str, **kwargs: Any) -> httpx.Response:
        resp = await self._request(method, path, **kwargs)
        if not self._is_session_expired(resp):
            return resp
        if await self.renew():
            resp = await self._request(method, path, **kwargs)
            if not self._is_session_expired(resp):
                return resp
        raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")

    # -------------------------------------------------------------------- login
    async def fetch_login_uid(self) -> str:
        resp = await self._request("GET", "/api/auth/getLoginUid", auth=False)
        if resp.status_code != 200:
            raise WeReadError(f"获取登录二维码失败（HTTP {resp.status_code}）")
        doc = self._json(resp)
        data = doc.get("data") if isinstance(doc.get("data"), dict) else {}
        uid = doc.get("uid") or data.get("uid")
        if not uid:
            raise WeReadError("获取登录二维码失败：缺少 uid")
        return str(uid)

    async def poll_login(self, uid: str) -> dict:
        path = f"/api/auth/getLoginInfo?uid={protocol.url_encode(uid)}&otp="
        resp = await self._request("GET", path, auth=True)
        if resp.status_code != 200:
            if resp.status_code in (401, 403):
                # 登录票据已失效（被新二维码覆盖或已过期），按过期处理而不是网络错误。
                doc = None
                try:
                    doc = resp.json()
                except Exception:
                    pass
                if isinstance(doc, dict) and doc.get("statusCode") == 401:
                    return {"succeed": False, "vid": "", "logicCode": "LOGIN_TIMEOUT"}
            raise WeReadError(f"轮询登录状态失败（HTTP {resp.status_code}）")
        doc = self._json(resp)
        succeed = bool(doc.get("succeed") or doc.get("success") or doc.get("succ"))
        vid = str(doc.get("vid") or doc.get("webLoginVid") or doc.get("userVid") or doc.get("user_vid") or "")
        token = str(doc.get("accessToken") or doc.get("token") or "")
        logic = str(doc.get("logicCode") or doc.get("logic_code") or "")
        if succeed:
            # 部分接口把登录态放在 Set-Cookie（_absorb_cookies 已吸收），JSON 里不一定重复返回。
            if not vid:
                vid = self._cookies.get("wr_vid", "")
            if not token:
                token = self._cookies.get("wr_skey", "")
            if vid and token:
                self._cookies["wr_vid"] = vid
                self._cookies["wr_skey"] = token
                self.save_session()
                return {"succeed": True, "vid": vid, "logicCode": logic}
            logger.warning("weread login succeeded but missing credentials keys=%s", sorted(doc.keys()))
        return {"succeed": False, "vid": "", "logicCode": logic}

    async def verify_login(self) -> list[dict]:
        """Cheap authenticated call used after cookie import to verify session."""
        return await self.sync_shelf()

    # -------------------------------------------------------------------- shelf
    async def sync_shelf(self) -> list[dict]:
        resp = await self._auth_request("GET", "/web/shelf/sync")
        if resp.status_code in (401, 403):
            raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
        if resp.status_code != 200:
            raise WeReadError(f"同步书架失败（HTTP {resp.status_code}）")
        doc = self._json(resp)
        if self._errcode(doc) == -2012:
            raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
        if self._errcode(doc) != 0:
            raise WeReadError(f"同步书架失败（错误码 {self._errcode(doc)}）")
        raw_books = doc.get("books")
        if not isinstance(raw_books, list):
            data = doc.get("data") if isinstance(doc.get("data"), dict) else {}
            raw_books = data.get("books") if isinstance(data.get("books"), list) else []
        books: list[dict] = []
        for item in raw_books:
            if not isinstance(item, dict):
                continue
            book_id = str(item.get("bookId") or item.get("book_id") or "").strip()
            if not book_id:
                continue
            cover = protocol.normalize_cover_url(str(item.get("cover") or item.get("coverUrl") or ""))
            try:
                read_time = int(item.get("readUpdateTime") or 0)
            except (TypeError, ValueError):
                read_time = 0
            books.append(
                {
                    "book_id": book_id,
                    "title": str(item.get("title") or "未命名").strip() or "未命名",
                    "author": str(item.get("author") or "").strip(),
                    "cover": cover,
                    "read_update_time": read_time,
                }
            )
        books.sort(key=lambda b: b["read_update_time"], reverse=True)
        return books

    # -------------------------------------------------------------------- books
    async def book_info(self, book_id: str) -> dict:
        book_id = check_book_id(book_id)
        last_error: Exception | None = None
        for attempt in range(4):
            if attempt:
                await asyncio.sleep(1.2 * attempt)
            try:
                resp = await self._auth_request("GET", f"/web/book/info?bookId={protocol.url_encode(book_id)}")
            except WeReadSessionExpired:
                raise
            except WeReadError as exc:
                last_error = exc
                continue
            if resp.status_code in (401, 403):
                raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
            if resp.status_code != 200:
                last_error = WeReadError(f"获取书籍详情失败（HTTP {resp.status_code}）")
                continue
            try:
                doc = self._json(resp)
            except WeReadError as exc:
                last_error = exc
                continue
            if self._errcode(doc) == -2012:
                raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
            data = doc.get("data") if isinstance(doc.get("data"), dict) else doc
            if not isinstance(data, dict) or not (data.get("title") or data.get("bookId")):
                last_error = WeReadError("获取书籍详情失败")
                continue
            cover = protocol.normalize_cover_url(str(data.get("cover") or ""))
            category = data.get("category")
            if not category and isinstance(data.get("categories"), list):
                cats = []
                for c in data["categories"]:
                    if isinstance(c, dict) and c.get("title"):
                        cats.append(str(c["title"]))
                category = cats[0] if cats else ""

            def _int(key: str) -> int:
                try:
                    return int(data.get(key) or 0)
                except (TypeError, ValueError):
                    return 0

            return {
                "book_id": str(data.get("bookId") or book_id),
                "title": str(data.get("title") or "").strip(),
                "author": str(data.get("author") or "").strip(),
                "intro": str(data.get("intro") or "").strip(),
                "cover": cover,
                "publisher": str(data.get("publisher") or "").strip(),
                "category": str(category or "").strip(),
                "total_words": _int("totalWords") or _int("wordCount"),
                "new_rating": _int("newRating"),
                "new_rating_count": _int("newRatingCount"),
            }
        raise last_error or WeReadError("获取书籍详情失败")

    async def fetch_toc(self, book_id: str) -> list[dict]:
        book_id = check_book_id(book_id)
        body = json.dumps({"bookIds": [book_id]}, separators=(",", ":")).encode("utf-8")
        last_error: Exception | None = None
        for attempt in range(3):
            if attempt:
                await asyncio.sleep(1.5 * attempt)
            try:
                resp = await self._auth_request(
                    "POST",
                    "/web/book/chapterInfos",
                    body=body,
                    headers={"Content-Type": "application/json;charset=UTF-8"},
                )
            except WeReadSessionExpired:
                raise
            except WeReadError as exc:
                last_error = exc
                continue
            if resp.status_code in (401, 403):
                raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
            if resp.status_code != 200:
                last_error = WeReadError(f"获取目录失败（HTTP {resp.status_code}）")
                continue
            try:
                doc = self._json(resp)
            except WeReadError as exc:
                last_error = exc
                continue
            if self._errcode(doc) == -2012:
                raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
            data = doc.get("data")
            item: Any = None
            if isinstance(data, list) and data:
                item = data[0]
            elif isinstance(data, dict):
                item = data
            if not isinstance(item, dict):
                item = doc
            raw = item.get("updated") or item.get("chapterInfos") or item.get("chapters") or []
            if not isinstance(raw, list):
                last_error = WeReadError("获取目录失败")
                continue
            chapters: list[dict] = []
            for i, ch in enumerate(raw):
                if not isinstance(ch, dict):
                    continue
                uid = str(ch.get("chapterUid") or ch.get("chapter_uid") or "").strip()
                if not uid:
                    continue
                paid = ch.get("paid")
                if isinstance(paid, str):
                    paid = paid not in ("", "0", "false", "False")
                try:
                    idx = int(ch.get("chapterIdx") if ch.get("chapterIdx") is not None else i)
                except (TypeError, ValueError):
                    idx = i
                try:
                    words = int(ch.get("wordCount") or 0)
                except (TypeError, ValueError):
                    words = 0
                chapters.append(
                    {
                        "uid": uid,
                        "idx": idx,
                        "title": str(ch.get("title") or f"第 {i + 1} 章").strip() or f"第 {i + 1} 章",
                        "paid": bool(paid),
                        "word_count": words,
                    }
                )
            if chapters:
                return chapters
            last_error = WeReadError("目录为空：该书可能已下架或账号无权限")
        raise last_error or WeReadError("获取目录失败")

    # ----------------------------------------------------------------- chapters
    async def _reader_psvts(self, book_id: str, chapter_uid: str) -> tuple[str, str]:
        path = f"/web/reader/{protocol.encode_id(book_id)}k{protocol.encode_id(chapter_uid)}"
        referer = protocol.HOST + path
        resp = await self._auth_request("GET", path, headers={"Referer": referer})
        if resp.status_code == 401:
            raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
        if resp.status_code == 403:
            raise WeReadUnavailable("章节无法访问（可能需要购买或会员）")
        if resp.status_code == 429:
            raise WeReadError("微信读书请求过于频繁（HTTP 429）")
        if resp.status_code != 200:
            raise WeReadError(f"获取章节上下文失败（HTTP {resp.status_code}）")
        psvts = protocol.extract_psvts(resp.content)
        if not psvts or not protocol.is_safe_token(psvts):
            if self._rate_limited_response(resp):
                raise WeReadError("微信读书请求过于频繁")
            raise WeReadUnavailable("章节暂不可用（可能需要购买或会员）")
        return psvts, referer

    async def _post_chapter(self, endpoint: str, body: str, referer: str) -> httpx.Response:
        return await self._auth_request(
            "POST",
            f"/web/book/chapter/{endpoint}",
            body=body.encode("utf-8"),
            headers={
                "Content-Type": "application/json;charset=UTF-8",
                "Referer": referer,
            },
        )

    async def fetch_chapter(self, book_id: str, chapter: dict, chapter_index: int) -> dict:
        """Return {'kind':'chapter', 'xhtml': bytes, 'images': [...]} or {'kind':'whole_epub', 'data': bytes}."""
        uid = chapter["uid"]
        title = chapter.get("title") or ""
        paid = bool(chapter.get("paid"))
        last_error: Exception | None = None
        for attempt in range(6):
            if attempt:
                await asyncio.sleep(min(5.0, 1.0 * (2 ** (attempt - 1))))
            try:
                psvts, referer = await self._reader_psvts(book_id, uid)
            except (WeReadSessionExpired, WeReadUnavailable):
                raise
            except WeReadError as exc:
                last_error = exc
                logger.warning(
                    "weread reader psvts retry book=%s chapter=%s attempt=%d err=%s",
                    book_id, uid, attempt + 1, exc,
                )
                continue
            body = protocol.make_content_body(book_id, uid, psvts)
            resp = await self._post_chapter("e_0", body, referer)
            if resp.status_code == 401:
                raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
            if resp.status_code == 403:
                last_error = WeReadUnavailable("章节无法访问（可能需要购买或会员）")
                continue
            if resp.status_code != 200:
                last_error = WeReadError(f"下载章节失败（HTTP {resp.status_code}）")
                continue
            raw0 = resp.content
            if protocol.empty_object(raw0):
                last_error = WeReadIntegrityError("章节内容为空")
                continue
            kind = protocol.classify_primary_response(raw0)
            if kind == "session":
                if await self.renew():
                    continue
                raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
            if kind == "json_meta":
                t0 = await self._post_chapter("t_0", body, referer)
                if self._rate_limited_response(t0):
                    last_error = WeReadError("微信读书请求过于频繁，请稍后重试")
                    continue
                if t0.status_code == 403 or protocol.empty_object(t0.content):
                    last_error = WeReadIntegrityError("文本分片为空")
                    continue
                if t0.status_code != 200:
                    last_error = WeReadError(f"下载章节失败（HTTP {t0.status_code}）")
                    continue
                t1 = await self._post_chapter("t_1", body, referer)
                if self._rate_limited_response(t1):
                    last_error = WeReadError("微信读书请求过于频繁，请稍后重试")
                    continue
                if t1.status_code == 403 or protocol.empty_object(t1.content):
                    last_error = WeReadIntegrityError("文本分片为空")
                    continue
                if t1.status_code != 200:
                    last_error = WeReadError(f"下载章节失败（HTTP {t1.status_code}）")
                    continue
                decoded = protocol.decode_chapter_shards([t0.content, t1.content])
                if decoded is None:
                    last_error = WeReadIntegrityError("章节校验失败")
                    continue
                doc, images = sanitize_chapter(
                    decoded, title=title, chapter_index=chapter_index, plain_text=True
                )
                self._note_request_success()
                return {"kind": "chapter", "xhtml": doc, "images": images}
            if kind == "zip":
                self._note_request_success()
                return {"kind": "whole_epub", "data": raw0}
            if kind == "shard":
                e1 = await self._post_chapter("e_1", body, referer)
                if self._rate_limited_response(e1):
                    last_error = WeReadError("微信读书请求过于频繁，请稍后重试")
                    continue
                if e1.status_code == 403 or protocol.empty_object(e1.content):
                    last_error = WeReadIntegrityError("内容分片为空")
                    continue
                if e1.status_code != 200:
                    last_error = WeReadError(f"下载章节失败（HTTP {e1.status_code}）")
                    continue
                e3 = await self._post_chapter("e_3", body, referer)
                if self._rate_limited_response(e3):
                    last_error = WeReadError("微信读书请求过于频繁，请稍后重试")
                    continue
                if e3.status_code == 403 or protocol.empty_object(e3.content):
                    last_error = WeReadIntegrityError("内容分片为空")
                    continue
                if e3.status_code != 200:
                    last_error = WeReadError(f"下载章节失败（HTTP {e3.status_code}）")
                    continue
                decoded = protocol.decode_chapter_shards([raw0, e1.content, e3.content])
                if decoded is None:
                    last_error = WeReadIntegrityError("章节校验失败")
                    continue
                if decoded[:4] == b"PK\x03\x04":
                    self._note_request_success()
                    return {"kind": "whole_epub", "data": decoded}
                if paid and not _has_allowed_xhtml_tag(decoded):
                    last_error = WeReadUnavailable("该账号暂无完整阅读权限（仅可试读）")
                    continue
                doc, images = sanitize_chapter(
                    decoded, title=title, chapter_index=chapter_index, plain_text=False
                )
                self._note_request_success()
                return {"kind": "chapter", "xhtml": doc, "images": images}
            if kind == "json_error":
                code = 0
                try:
                    err_doc = json.loads(raw0.decode("utf-8", "replace"))
                    if isinstance(err_doc, dict):
                        code = self._errcode(err_doc)
                except Exception:
                    code = 0
                logger.warning(
                    "weread chapter unavailable book=%s chapter=%s attempt=%d body=%s",
                    book_id, uid, attempt + 1, raw0[:160].decode("utf-8", "replace"),
                )
                if code == -10102:
                    last_error = WeReadError("微信读书请求过于频繁，请稍后重试")
                else:
                    last_error = WeReadIntegrityError("章节内容暂不可用")
                continue
            last_error = WeReadIntegrityError("主分片校验失败")
        if isinstance(last_error, (WeReadUnavailable, WeReadSessionExpired)):
            raise last_error
        raise last_error or WeReadIntegrityError("章节下载失败")

    # ------------------------------------------------------------------- images
    async def _fetch_image(self, url: str, max_bytes: int = 4 * 1024 * 1024) -> bytes | None:
        normalized = protocol.normalize_image_url(url)
        if normalized is None:
            return None
        url, expected_ext = normalized
        is_weread = url.startswith(protocol.HOST + "/")
        resp = await self._request(
            "GET",
            url,
            headers={
                "Accept": "image/avif,image/webp,image/apng,image/*,*/*;q=0.8",
                "Referer": protocol.HOST + "/",
            },
            auth=is_weread,
            follow_redirects=True,
            timeout=30.0,
        )
        if resp.status_code != 200:
            return None
        data = resp.content
        if not data or len(data) > max_bytes:
            return None
        if _image_magic(data) != expected_ext:
            return None
        return data

    async def fetch_cover(self, url: str) -> tuple[bytes, str] | None:
        if not url:
            return None
        resp = await self._request(
            "GET",
            url,
            headers={"Accept": "image/*,*/*;q=0.8", "Referer": protocol.HOST + "/"},
            auth=url.startswith(protocol.HOST + "/"),
            follow_redirects=True,
            timeout=30.0,
        )
        if resp.status_code != 200:
            return None
        data = resp.content
        if not data or len(data) > 4 * 1024 * 1024:
            return None
        ext = _image_magic(data)
        return (data, ext) if ext else None

    # ------------------------------------------------------------------- store
    @staticmethod
    def _store_book(item: dict, book_info: dict | None = None) -> dict:
        bi = book_info if isinstance(book_info, dict) else (item.get("bookInfo") if isinstance(item.get("bookInfo"), dict) else item)
        if not isinstance(bi, dict):
            return {}

        def _int(key: str, source: dict | None = None) -> int:
            src = source if source is not None else bi
            try:
                return int(src.get(key) or 0)
            except (TypeError, ValueError):
                return 0

        category = str(bi.get("category") or "").strip()
        if not category and isinstance(bi.get("categories"), list):
            for entry in bi["categories"]:
                if isinstance(entry, dict) and entry.get("title"):
                    category = str(entry["title"]).strip()
                    break
        try:
            price = float(bi.get("price") or 0)
        except (TypeError, ValueError):
            price = 0.0
        return {
            "book_id": str(bi.get("bookId") or "").strip(),
            "title": str(bi.get("title") or "").strip(),
            "author": str(bi.get("author") or "").strip(),
            "cover": protocol.normalize_cover_url(str(bi.get("cover") or "")),
            "intro": str(bi.get("intro") or "").strip(),
            "category": category,
            "publisher": str(bi.get("publisher") or "").strip(),
            "rating": _int("newRating"),
            "rating_count": _int("newRatingCount"),
            "reading_count": _int("readingCount") or _int("readingCount", item),
            "price": price,
            "pay_type": _int("payType"),
            "free": bool(bi.get("free")),
            "soldout": bool(_int("soldout")),
        }

    async def store_search(self, keyword: str) -> list[dict]:
        keyword = (keyword or "").strip()
        if not keyword:
            return []
        path = f"/web/search/global?keyword={protocol.url_encode(keyword)}"
        resp = await self._request("GET", path)
        if resp.status_code == 429:
            raise WeReadError("微信读书搜索请求过于频繁，请稍后再试")
        if resp.status_code != 200:
            raise WeReadError(f"书城搜索失败（HTTP {resp.status_code}）")
        doc = self._json(resp)
        raw = doc.get("books")
        books: list[dict] = []
        if isinstance(raw, list):
            for item in raw:
                if not isinstance(item, dict):
                    continue
                book = self._store_book(item)
                if book.get("book_id") and book.get("title"):
                    books.append(book)
        return books

    async def add_to_shelf(self, book_id: str) -> dict:
        book_id = check_book_id(book_id)
        body = json.dumps({"bookIds": [book_id]}, ensure_ascii=False).encode("utf-8")
        resp = await self._auth_request(
            "POST",
            "/web/shelf/add",
            body=body,
            headers={"Content-Type": "application/json;charset=UTF-8"},
        )
        if resp.status_code in (401, 403):
            raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
        if resp.status_code == 429:
            raise WeReadError("微信读书请求过于频繁，请稍后再试")
        if resp.status_code != 200:
            raise WeReadError(f"加入书架失败（HTTP {resp.status_code}）")
        doc = self._json(resp)
        code = self._errcode(doc)
        if code == -2012:
            raise WeReadSessionExpired("微信读书登录已失效，请重新扫码登录")
        data = doc.get("data")
        if code != 0 or (isinstance(data, (int, float)) and int(data) == 0):
            message = str(doc.get("errMsg") or doc.get("errmsg") or "").strip()
            raise WeReadError(f"加入书架失败{('：' + message) if message else ''}")
        return {"book_id": book_id, "added": True}

    async def store_list(self, channel: str, max_index: int = 0) -> dict:
        channel = re.sub(r"[^a-z0-9_]", "", (channel or "all").lower())[:48] or "all"
        max_index = max(0, int(max_index))
        # 榜单用 rank=1；数字 id 为分类目录，官方分类页使用 rank=0。
        rank = 0 if channel.isdigit() else 1
        path = f"/web/bookListInCategory/{channel}?maxIndex={max_index}&rank={rank}"
        resp = await self._request("GET", path)
        if resp.status_code == 429:
            raise WeReadError("书城请求过于频繁，请稍后再试")
        if resp.status_code != 200:
            raise WeReadError(f"获取书城列表失败（HTTP {resp.status_code}）")
        doc = self._json(resp)
        raw = doc.get("books")
        books: list[dict] = []
        if isinstance(raw, list):
            for item in raw:
                if not isinstance(item, dict):
                    continue
                bi = item.get("bookInfo") if isinstance(item.get("bookInfo"), dict) else None
                book = self._store_book(item, bi)
                if book.get("book_id") and book.get("title"):
                    books.append(book)
        try:
            total = int(doc.get("totalCount") or 0)
        except (TypeError, ValueError):
            total = 0
        next_index = max_index + len(books)
        has_more = bool(len(books) > 0 and (doc.get("hasMore") not in (0, False, "0") or (total and next_index < total)))
        return {
            "channel": channel,
            "books": books,
            "next_max_index": next_index,
            "has_more": bool(has_more and next_index < 480),
            "total": total,
        }

    # ------------------------------------------------------------------ prepare
    async def prepare_book(
        self,
        book_id: str,
        out_path: Path,
        *,
        embed_images: bool = True,
        max_images: int = 400,
        chapter_delay_ms: int = 200,
        progress: ProgressFn | None = None,
        resume_dir: Path | None = None,
        should_pause: Callable[[], bool] | None = None,
    ) -> dict:
        """Download a whole book and produce an EPUB at ``out_path``.

        When ``resume_dir`` is provided, each completed chapter (and its images)
        is atomically persisted so a later run can continue from the last
        completed chapter after crash / restart / failure. ``should_pause`` is
        checked at chapter boundaries and raises ``WeReadPaused`` (checkpoints
        kept) so the caller can resume later from the same place.

        Raises WeReadSessionExpired / WeReadUnavailable / WeReadPaused / WeReadError.
        """
        book_id = check_book_id(book_id)
        out_path = Path(out_path)
        resume_path = Path(resume_dir) if resume_dir is not None else None

        def report(value: float, message: str) -> None:
            if progress is not None:
                try:
                    progress(max(0.0, min(1.0, value)), message)
                except Exception:
                    logger.exception("weread progress callback failed")

        if not self.logged_in:
            raise WeReadSessionExpired("尚未登录微信读书")
        report(0.01, "获取书籍信息")
        detail = await self.book_info(book_id)
        report(0.03, "获取目录")
        chapters = await self.fetch_toc(book_id)
        if not chapters:
            raise WeReadError("目录为空：该书可能已下架或账号无权限")

        title = detail.get("title") or f"微信读书 {book_id}"
        author = detail.get("author") or ""
        total = len(chapters)
        image_urls: dict[str, str] = {}
        delay_s = max(0.0, chapter_delay_ms / 1000.0)
        fingerprint = hashlib.sha256(
            "\n".join(
                f"{ch.get('uid') or ''}|{1 if ch.get('paid') else 0}|{ch.get('title') or ''}"
                for ch in chapters
            ).encode("utf-8")
        ).hexdigest()
        epub_chapters: list[EpubChapter] = []
        assets: list[ImageAsset] = []
        completed = 0
        checkpoint_meta: dict[str, Any] = {}
        if resume_path is not None:
            loaded_count, loaded_chapters, loaded_assets, kept_images = _resume_load(
                resume_path, book_id, fingerprint, chapters
            )
            if loaded_count > 0:
                completed = loaded_count
                epub_chapters = loaded_chapters
                assets = loaded_assets
                checkpoint_meta = {
                    "version": _RESUME_VERSION,
                    "book_id": book_id,
                    "title": title,
                    "author": author,
                    "toc_fingerprint": fingerprint,
                    "total": total,
                    "completed": completed,
                    "images": kept_images,
                }
                report(0.04 + 0.86 * completed / total, f"从第 {completed + 1}/{total} 章继续")
            else:
                _resume_reset(resume_path)
                checkpoint_meta = {
                    "version": _RESUME_VERSION,
                    "book_id": book_id,
                    "title": title,
                    "author": author,
                    "toc_fingerprint": fingerprint,
                    "total": total,
                    "completed": 0,
                    "images": {},
                }
        image_count = len(assets)

        def _paused() -> bool:
            return should_pause is not None and bool(should_pause())

        for index, chapter in enumerate(chapters):
            if index < completed:
                continue
            if _paused():
                raise WeReadPaused("已暂停")
            result = await self.fetch_chapter(book_id, chapter, index)
            if result["kind"] == "whole_epub":
                data = result["data"]
                if data[:4] != b"PK\x03\x04":
                    raise WeReadIntegrityError("整本内容不是有效 EPUB")
                tmp = out_path.with_name(out_path.name + ".tmp")
                _atomic_write(tmp, data)
                os.replace(tmp, out_path)
                report(1.0, "完成")
                return {
                    "path": str(out_path),
                    "size": out_path.stat().st_size,
                    "sha256": hashlib.sha256(data).hexdigest(),
                    "title": title,
                    "author": author,
                    "chapters": total,
                    "images": 0,
                    "mode": "whole_zip",
                }
            doc: bytes = result["xhtml"]
            images: list[dict] = result["images"]
            missing: set[str] = set()
            chapter_assets: list[ImageAsset] = []
            for img in images:
                href, url = img["href"], img["url"]
                if not embed_images or image_count >= max_images:
                    missing.add(href)
                    continue
                data = await self._fetch_image(url)
                if data is None:
                    missing.add(href)
                    continue
                ext = protocol.image_ext(url) or img["ext"]
                media = "image/jpeg" if ext == "jpg" else "image/png"
                asset = ImageAsset(href=href, data=data, media_type=media)
                chapter_assets.append(asset)
                assets.append(asset)
                image_urls[href] = url
                image_count += 1
            if missing:
                doc = strip_missing_images(doc.decode("utf-8", "replace"), missing).encode("utf-8")
            epub_chapters.append(EpubChapter(title=chapter["title"], xhtml=doc))
            if resume_path is not None:
                try:
                    _atomic_write(resume_path / "chapters" / f"{index:04d}.xhtml", doc)
                    entries: list[dict] = []
                    for seq, asset in enumerate(chapter_assets):
                        ext = "png" if asset.media_type == "image/png" else "jpg"
                        rel = f"images/{index:04d}_{seq}.{ext}"
                        _atomic_write(resume_path / rel, asset.data)
                        entries.append({"href": asset.href, "file": rel, "media_type": asset.media_type})
                    checkpoint_meta["images"][str(index)] = entries
                    checkpoint_meta["completed"] = index + 1
                    _atomic_write(
                        resume_path / "checkpoint.json",
                        json.dumps(checkpoint_meta, ensure_ascii=False, separators=(",", ":")).encode("utf-8"),
                    )
                except OSError:
                    logger.warning(
                        "weread checkpoint write failed book=%s chapter=%s", book_id, index, exc_info=True
                    )
            report(0.04 + 0.86 * (index + 1) / total, f"正在整理第 {index + 1}/{total} 章")
            if delay_s and index + 1 < total:
                await asyncio.sleep(delay_s)

        cover = None
        if _paused():
            raise WeReadPaused("已暂停")
        report(0.93, "处理封面")
        cover_url = detail.get("cover") or ""
        if cover_url:
            fetched = await self.fetch_cover(cover_url)
            if fetched is not None:
                cover_data, cover_ext = fetched
                cover = {
                    "href": f"cover.{cover_ext}",
                    "data": cover_data,
                    "media_type": "image/jpeg" if cover_ext == "jpg" else "image/png",
                }

        report(0.96, "生成 EPUB")
        book = EpubBook(
            book_id=book_id,
            title=title,
            author=author,
            chapters=epub_chapters,
            images=assets,
            cover_href=cover["href"] if cover else "",
            cover_media_type=cover["media_type"] if cover else "",
            cover_data=cover["data"] if cover else b"",
        )
        build_epub(book, out_path)
        digest = hashlib.sha256(out_path.read_bytes()).hexdigest()
        report(1.0, "完成")
        return {
            "path": str(out_path),
            "size": out_path.stat().st_size,
            "sha256": digest,
            "title": title,
            "author": author,
            "chapters": total,
            "images": image_count,
            "mode": "generated",
        }

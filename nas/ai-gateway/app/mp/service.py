"""公众号（MP）服务：识别微读书架里的公众号、同步往期文章、按需抓正文与图片。

设计见 ``docs/20270101_01-公众号阅读功能设计.md``。核心事实（2027-01-01 实测）：

- 在微信读书里「加入书架」的公众号会出现在微读书架，bookId 形如
  ``MP_WXS_<biz>``；所以订阅 = 微读书架同步，无需額外账号。
- 往期文章：``GET /web/mp/articles?bookId=...&offset=<分组偏移>``，每页约
  20 个群发分组、约 50 篇；``errcode -2041`` 是风控，需要冷却。
- 正文：``GET /web/mp/content?reviewId=MP_WXS_..._WR...`` 返回 HTML；
  图片统一由 NAS 带 Referer 下载、转灰度、限宽并缓存。
"""
from __future__ import annotations

import asyncio
import io
import json
import logging
import os
import time
from pathlib import Path
from typing import Any

import httpx

from ..config import Settings, get_settings
from ..weread.client import WeReadError, WeReadSessionExpired
from ..weread.protocol import url_encode
from ..weread.service import get_weread_service
from . import clean, protocol
from .protocol import MPError, MPNotSubscribed, MPRateLimited, MPSessionExpired
from .wxmp import WxFreqLimited, WxMpClient, WxSessionExpired

logger = logging.getLogger(__name__)

_IMG_UA = (
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/135.0.0.0 Safari/537.36 Edg/135.0.0.0"
)


def _now() -> int:
    return int(time.time())


def _atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    with open(tmp, "wb") as fh:
        fh.write(data)
        fh.flush()
    os.replace(tmp, path)


def _process_image(data: bytes, max_width: int, max_kb: int) -> tuple[bytes, int, int]:
    """转灰度、限宽、压到 max_kb 以内；缺 Pillow 时原样返回。"""
    try:
        from PIL import Image
    except Exception:
        return data, 0, 0
    try:
        with Image.open(io.BytesIO(data)) as im:
            if im.mode not in ("L",):
                im = im.convert("L")
            width, height = im.size
            if width > max_width > 0:
                height = max(1, int(height * max_width / width))
                width = max_width
                im = im.resize((width, height), Image.LANCZOS)
            buf = io.BytesIO()
            quality = 82
            while True:
                buf.seek(0)
                buf.truncate()
                im.save(buf, format="JPEG", quality=quality, optimize=True)
                if buf.tell() <= max_kb * 1024 or quality <= 40:
                    break
                quality -= 12
            return buf.getvalue(), width, height
    except Exception:
        logger.info("mp image process failed, fallback raw", exc_info=True)
        return data, 0, 0


def _process_avatar(data: bytes) -> bytes:
    try:
        from PIL import Image
    except Exception:
        return data
    try:
        with Image.open(io.BytesIO(data)) as im:
            im = im.convert("RGB")
            side = min(im.size)
            left = (im.width - side) // 2
            top = (im.height - side) // 2
            im = im.crop((left, top, left + side, top + side)).resize((120, 120), Image.LANCZOS)
            buf = io.BytesIO()
            im.save(buf, format="JPEG", quality=85)
            return buf.getvalue()
    except Exception:
        return data


class MpService:
    def __init__(self, settings: Settings | None = None) -> None:
        self.settings = settings or get_settings()
        self.root = self.settings.data_dir / "mp"
        self.articles_dir = self.root / "articles"
        self.content_dir = self.root / "content"
        self.covers_dir = self.root / "covers"
        self.images_dir = self.root / "images"
        for folder in (self.articles_dir, self.content_dir, self.covers_dir, self.images_dir):
            folder.mkdir(parents=True, exist_ok=True)
        self.state_path = self.root / "accounts.json"
        self._state: dict[str, Any] = {
            "accounts": {},
            "cooldown_until": 0,
            "cooldown_streak": 0,
            "last_sync_at": 0,
            "last_error": "",
            "wx_cookie": "",
            "wx_token": "",
            "wx_freq_until": 0,
        }
        self._load_state()
        self._sync_lock = asyncio.Lock()
        self._content_locks: dict[str, asyncio.Lock] = {}
        self._thumb_locks: dict[str, asyncio.Lock] = {}
        self._sync_running = False
        # 正文接口风控冷却（内存态）：连续被验证页拦截时，冷却期内点开文章不再打上游
        self._content_cooldown_until = 0
        self._bg_tasks: set[asyncio.Task] = set()
        self._sync_task: asyncio.Task | None = None
        self._loop_task: asyncio.Task | None = None
        self._last_req = 0.0

    # ------------------------------------------------------------------ storage
    def _load_state(self) -> None:
        try:
            raw = json.loads(self.state_path.read_text(encoding="utf-8"))
        except Exception:
            raw = {}
        if isinstance(raw, dict):
            accounts = raw.get("accounts") if isinstance(raw.get("accounts"), dict) else {}
            last_error = str(raw.get("last_error") or "")
            cooldown_until = int(raw.get("cooldown_until") or 0)
            streak = int(raw.get("cooldown_streak") or 0)
            if streak == 0 and cooldown_until > 0 and "-2041" in last_error:
                # 旧版本状态没有 streak：已经命中过 -2041 且仍在冷却，按已连续失败 2 次起算
                streak = 2
            self._state = {
                "accounts": {str(k): v for k, v in accounts.items() if isinstance(v, dict)},
                "cooldown_until": cooldown_until,
                "cooldown_streak": streak,
                "last_sync_at": int(raw.get("last_sync_at") or 0),
                "last_error": last_error,
                "wx_cookie": str(raw.get("wx_cookie") or ""),
                "wx_token": str(raw.get("wx_token") or ""),
                "wx_freq_until": int(raw.get("wx_freq_until") or 0),
            }

    def _save_state(self) -> None:
        data = json.dumps(self._state, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        _atomic_write(self.state_path, data)

    def _index_path(self, mp_id: str) -> Path:
        return self.articles_dir / f"{mp_id}.json"

    def _load_index(self, mp_id: str) -> dict:
        try:
            data = json.loads(self._index_path(mp_id).read_text(encoding="utf-8"))
        except Exception:
            return {}
        return data if isinstance(data, dict) else {}

    def _save_index(self, mp_id: str, data: dict) -> None:
        _atomic_write(
            self._index_path(mp_id),
            json.dumps(data, ensure_ascii=False, separators=(",", ":")).encode("utf-8"),
        )

    def _content_path(self, article_id: str) -> Path:
        return self.content_dir / f"{article_id}.json"

    def _base_url(self) -> str:
        return self.settings.public_base_url.rstrip("/")

    def _article_cover_url(self, raw: str, article_id: str) -> str:
        """列表/正文封面统一走 NAS 代理（原始 mmbiz 链接有防盗链，设备直连会被拦）。"""
        if not raw or not article_id:
            return ""
        return f"{self._base_url()}/api/mp/thumbs/{article_id}"

    # ------------------------------------------------------------------ requests
    async def _pace(self) -> None:
        delay = max(0.0, self.settings.mp_request_delay_ms / 1000.0)
        wait = delay - (time.monotonic() - self._last_req)
        if self._last_req and wait > 0:
            await asyncio.sleep(wait)
        self._last_req = time.monotonic()

    async def _get(self, path: str) -> Any:
        client = get_weread_service().client
        if not client.logged_in:
            raise MPSessionExpired("微信读书未登录，请先在管理页 /weread 扫码登录")
        await self._pace()
        try:
            resp = await client._auth_request("GET", path)
        except WeReadSessionExpired as exc:
            raise MPSessionExpired(str(exc)) from exc
        except WeReadError as exc:
            raise MPError(str(exc)) from exc
        try:
            doc = resp.json()
        except Exception:
            doc = None
        hint = ""
        if doc is None:
            # HTTP 200 却拿不到 JSON：把原始响应头部记进日志，便于定位风控验证页/登录页
            raw = getattr(resp, "content", b"") or b""
            headers = getattr(resp, "headers", None)
            ctype = (headers.get("content-type") or "").lower() if headers is not None else ""
            head = " ".join(raw[:200].decode("utf-8", "replace").split())[:160]
            logger.warning("mp non-json response: %s ctype=%s len=%d head=%s", path.split("?")[0], ctype, len(raw), head)
            low = head.lower()
            if "html" in ctype or low.startswith("<!doctype") or low.startswith("<html"):
                hint = "html"
            elif not raw:
                hint = "empty"
            else:
                hint = "nonjson"
        self._raise_for(resp.status_code, doc, hint=hint)
        return doc

    @staticmethod
    def _raise_for(status: int, doc: Any, hint: str = "") -> None:
        code = protocol.err_code(doc)
        if status in (401, 403) or code in (-2010, -2012):
            raise MPSessionExpired("微信读书登录已失效，请重新扫码登录")
        if code == -2041:
            raise MPRateLimited("微信读书风控中（-2041），稍后会自动恢复")
        if code == -2042:
            raise MPNotSubscribed("该公众号未被微信读书收录（-2042）")
        if status != 200 or doc is None:
            if hint == "html":
                # HTTP 200 却返回 HTML：一般是风控验证页/登录页，按风控走退避，别反复戳
                raise MPRateLimited("微信读书返回验证页（HTTP 200），疑似风控，稍后自动恢复")
            detail = {"empty": "空响应", "nonjson": "非 JSON 响应"}.get(hint, "")
            suffix = f"（{detail}）" if detail else ""
            raise MPError(f"微信读书返回异常{suffix}（HTTP {status}）")
        if code not in (0,):
            raise MPError(f"微信读书返回错误（errcode {code}）")

    async def _download_image(self, url: str) -> bytes:
        if not url:
            return b""
        try:
            async with httpx.AsyncClient(timeout=httpx.Timeout(20.0), follow_redirects=True) as http:
                resp = await http.get(
                    url,
                    headers={"User-Agent": _IMG_UA, "Referer": "https://mp.weixin.qq.com/"},
                )
                if resp.status_code != 200 or not resp.content or len(resp.content) > 8 * 1024 * 1024:
                    return b""
                return resp.content
        except httpx.HTTPError:
            logger.info("mp image download failed: %s", url[:120])
            return b""

    # ------------------------------------------------------------------ accounts
    def _public_account(self, acc: dict) -> dict:
        mp_id = str(acc.get("mp_id") or "")
        return {
            "mp_id": mp_id,
            "name": acc.get("name") or mp_id,
            "subscribed": bool(acc.get("subscribed", True)),
            "enabled": bool(acc.get("enabled", True)),
            "cover_url": f"{self._base_url()}/api/mp/covers/{mp_id}",
            "article_count": int(acc.get("article_count") or 0),
            "last_article_at": int(acc.get("last_article_at") or 0),
            "last_article_title": acc.get("last_article_title") or "",
            "last_sync_at": int(acc.get("last_sync_at") or 0),
            "last_error": acc.get("last_error") or "",
        }

    def _public_accounts(self) -> list[dict]:
        accounts = [a for a in self._state["accounts"].values() if isinstance(a, dict)]
        accounts.sort(key=lambda a: (-int(a.get("last_article_at") or 0), str(a.get("name") or "")))
        return [self._public_account(a) for a in accounts]

    async def accounts(self) -> list[dict]:
        """以微读书架为准刷新公众号列表（关注即订阅）。"""
        try:
            shelf = await get_weread_service().get_shelf()
        except WeReadSessionExpired as exc:
            raise MPSessionExpired(str(exc)) from exc
        books = [
            b
            for b in (shelf.get("books") or [])
            if isinstance(b, dict) and str(b.get("book_id") or "").startswith(protocol.MP_PREFIX)
        ]
        books = books[: self.settings.mp_max_accounts]
        accounts = self._state["accounts"]
        changed = False
        present: set[str] = set()
        for book in books:
            mp_id = str(book.get("book_id") or "").strip()
            if not mp_id:
                continue
            present.add(mp_id)
            name = str(book.get("title") or "").strip()
            acc = accounts.get(mp_id)
            if not isinstance(acc, dict):
                accounts[mp_id] = {
                    "mp_id": mp_id,
                    "name": name or mp_id,
                    "avatar": "",
                    "enabled": True,
                    "subscribed": True,
                    "last_sync_at": 0,
                    "last_error": "",
                    "article_count": 0,
                    "last_article_at": 0,
                    "last_article_title": "",
                }
                changed = True
            else:
                if name and acc.get("name") != name:
                    acc["name"] = name
                    changed = True
                if not acc.get("subscribed", True):
                    acc["subscribed"] = True
                    changed = True
        for mp_id, acc in accounts.items():
            if not isinstance(acc, dict):
                continue
            subscribed = mp_id in present
            if bool(acc.get("subscribed", True)) != subscribed:
                acc["subscribed"] = subscribed
                changed = True
        if changed:
            self._save_state()
        return self._public_accounts()

    def set_enabled(self, mp_id: str, enabled: bool) -> dict:
        mp_id = protocol.check_mp_id(mp_id)
        acc = self._state["accounts"].get(mp_id)
        if not isinstance(acc, dict):
            raise MPError("未关注的公众号")
        acc["enabled"] = bool(enabled)
        self._save_state()
        return self._public_account(acc)

    # ------------------------------------------------------------------ sync
    async def sync(self, *, manual: bool = False) -> dict:
        if not self.settings.mp_enabled:
            raise MPError("公众号功能未启用（MP_ENABLED=0）")
        async with self._sync_lock:
            self._sync_running = True
            summary = {"accounts": 0, "synced": 0, "failed": 0, "cooldown_until": 0, "error": ""}
            try:
                now = _now()
                cooldown_until = int(self._state.get("cooldown_until") or 0)
                if cooldown_until > now:
                    message = time.strftime("%H:%M", time.localtime(cooldown_until))
                    if manual:
                        raise MPRateLimited(f"微信读书风控冷却中，预计 {message} 后恢复", retry_after=cooldown_until - now)
                    summary["cooldown_until"] = cooldown_until
                    summary["error"] = "cooldown"
                    return summary
                accounts = await self.accounts()
                targets = [
                    a for a in accounts if a.get("subscribed") and a.get("enabled")
                ][: self.settings.mp_max_accounts]
                summary["accounts"] = len(targets)
                new_items: list[tuple[int, str]] = []
                for pub in targets:
                    acc = self._state["accounts"].get(pub["mp_id"])
                    if not isinstance(acc, dict):
                        continue
                    try:
                        saved = await self._sync_account(acc)
                        new_items.extend(saved or [])
                        summary["synced"] += 1
                    except MPRateLimited as exc:
                        # 指数退避：基础冷却 MP_COOLDOWN_MIN（默认 4h）逐次翻倍，封顶 24h；
                        # 冷却期内不请求，避免每 4h 试一次把 -2041 一直续着。成功一次即清零。
                        streak = int(self._state.get("cooldown_streak") or 0) + 1
                        base = max(60, self.settings.mp_cooldown_min * 60)
                        cooldown_s = min(base * (2 ** min(streak - 1, 4)), 24 * 3600)
                        until = _now() + cooldown_s
                        self._state["cooldown_until"] = until
                        self._state["cooldown_streak"] = streak
                        self._state["last_error"] = str(exc)
                        acc["last_error"] = str(exc)
                        self._save_state()
                        summary["cooldown_until"] = until
                        summary["failed"] += 1
                        summary["error"] = str(exc)
                        logger.info("mp rate limited: streak=%d next_retry_in=%ds", streak, cooldown_s)
                        return summary
                    except MPSessionExpired as exc:
                        self._state["last_error"] = str(exc)
                        self._save_state()
                        raise
                    except MPNotSubscribed as exc:
                        acc["last_error"] = str(exc)
                        acc["last_sync_at"] = _now()
                        self._save_state()
                        summary["failed"] += 1
                    except Exception as exc:  # noqa: BLE001
                        acc["last_error"] = f"{type(exc).__name__}: {exc}"
                        acc["last_sync_at"] = _now()
                        self._save_state()
                        summary["failed"] += 1
                        logger.exception("mp sync account failed %s", pub.get("mp_id"))
                self._state["last_sync_at"] = _now()
                self._state["cooldown_streak"] = 0
                self._state["cooldown_until"] = 0
                if summary["synced"] and not summary["failed"]:
                    self._state["last_error"] = ""
                self._save_state()
                if new_items:
                    await self._prefetch_contents(new_items)
                return summary
            finally:
                self._sync_running = False

    async def _sync_account(self, acc: dict) -> list[tuple[int, str]]:
        mp_id = str(acc["mp_id"])
        index = self._load_index(mp_id)
        existing = [a for a in (index.get("articles") or []) if isinstance(a, dict)]
        known = {str(a.get("id") or "") for a in existing}
        max_items = self.settings.mp_articles_per_account
        # 一页 20 个群发分组≈50 篇：单号每轮最多翻 2 页，避免首次同步连续打多请求撞风控
        max_pages = 2
        fresh_articles: list[dict] = []
        name = str(acc.get("name") or "")
        avatar = str(acc.get("avatar") or "")
        offset = 0
        pages = 0
        try:
            while pages < max_pages:
                doc = await self._get(f"/web/mp/articles?bookId={url_encode(mp_id)}&offset={offset}")
                arts, groups = protocol.parse_articles(doc)
                if groups <= 0:
                    break
                fresh = [a for a in arts if a["id"] not in known]
                for art in fresh:
                    known.add(art["id"])
                    fresh_articles.append(art)
                    if art.get("avatar") and not avatar:
                        avatar = str(art["avatar"])
                    if art.get("mp_name"):
                        name = str(art["mp_name"])
                pages += 1
                offset += groups
                if not fresh:
                    break
                if len(fresh_articles) >= max_items:
                    break
        except MPRateLimited:
            # 列表接口被限频或被新版废弃（社区实测恒 -2041）：降级为 cover 增量，
            # 每号只花 1 个请求拿最新一篇；cover 也失败再试公众平台通道，全挂才全局退避。
            saved = await self._sync_account_cover(mp_id, acc, existing, max_items)
            if saved is not None:
                return saved
            saved = await self._sync_account_wx(mp_id, acc, existing, max_items)
            if saved is not None:
                return saved
            raise
        return self._finalize_account_articles(mp_id, acc, name, avatar, fresh_articles, existing, max_items)

    async def _sync_account_cover(
        self, mp_id: str, acc: dict, existing: list[dict], max_items: int
    ) -> list[tuple[int, str]] | None:
        """列表接口失败时的兜底：GET /api/mp/cover?bookId= 只返回最新一篇文章。

        返回新增文章列表；cover 也失败（风控/登录失效/异常）返回 None，由调用方走全局退避。
        """
        try:
            doc = await self._get(f"/api/mp/cover?bookId={url_encode(mp_id)}")
        except (MPRateLimited, MPSessionExpired):
            return None
        except MPError as exc:
            logger.info("mp cover fallback failed %s: %s", mp_id, exc)
            return None
        review_id = str(doc.get("reviewId") or "").strip()
        index = self._load_index(mp_id)
        known = {str(a.get("id") or "") for a in (index.get("articles") or []) if isinstance(a, dict)}
        name = str(acc.get("name") or "") or str(doc.get("name") or "")
        avatar = str(acc.get("avatar") or "")
        now = _now()
        if not review_id or review_id in known:
            # 无文章（正常空态）或无新文章：cover 成功但无增量
            acc["last_error"] = ""
            acc["last_sync_at"] = now
            self._save_state()
            return []
        art = {
            "id": review_id,
            "mp_id": mp_id,
            "mp_name": name,
            "title": str(doc.get("title") or ""),
            "cover": str(doc.get("pic") or ""),
            # cover 响应不带发布时间，用采集时刻；后续列表同步成功会覆盖为真实时间
            "published_at": int(doc.get("time") or doc.get("createTime") or 0) or now,
            "read_num": int(doc.get("readNum") or 0),
            "like_num": int(doc.get("likeNum") or 0),
        }
        logger.info("mp cover fallback: new article %s… (%s)", review_id[:40], art["title"][:20])
        return self._finalize_account_articles(mp_id, acc, name, avatar, [art], existing, max_items)

    def _finalize_account_articles(
        self,
        mp_id: str,
        acc: dict,
        name: str,
        avatar: str,
        fresh_articles: list[dict],
        existing: list[dict],
        max_items: int,
    ) -> list[tuple[int, str]]:
        merged: dict[str, dict] = {}
        for art in fresh_articles + existing:
            aid = str(art.get("id") or "")
            if aid and aid not in merged:
                merged[aid] = art
        final = sorted(merged.values(), key=lambda a: (-int(a.get("published_at") or 0), str(a.get("id") or "")))[:max_items]
        now = _now()
        clean_articles = [
            {
                "id": a["id"],
                "mp_id": a.get("mp_id") or mp_id,
                "mp_name": a.get("mp_name") or name,
                "title": a.get("title") or "",
                "cover": a.get("cover") or "",
                "link": str(a.get("link") or ""),
                "published_at": int(a.get("published_at") or 0),
                "read_num": int(a.get("read_num") or 0),
                "like_num": int(a.get("like_num") or 0),
            }
            for a in final
        ]
        self._save_index(mp_id, {"mp_id": mp_id, "name": name or mp_id, "synced_at": now, "articles": clean_articles})
        acc["name"] = name or acc.get("name") or mp_id
        if avatar:
            acc["avatar"] = avatar
        acc["last_sync_at"] = now
        acc["last_error"] = ""
        acc["article_count"] = len(clean_articles)
        if clean_articles:
            acc["last_article_at"] = int(clean_articles[0]["published_at"])
            acc["last_article_title"] = clean_articles[0]["title"]
        self._save_state()
        new_ids = {str(a.get("id") or "") for a in fresh_articles}
        return [(int(a.get("published_at") or 0), a["id"]) for a in clean_articles if a["id"] in new_ids]

    # ------------------------------------------------------------- wx channel
    def _wx_client(self) -> WxMpClient | None:
        cookie = str(self._state.get("wx_cookie") or self.settings.mp_wx_cookie or "").strip()
        token = str(self._state.get("wx_token") or self.settings.mp_wx_token or "").strip()
        if not cookie or not token:
            return None
        return WxMpClient(cookie, token)

    def wx_status(self) -> dict:
        cookie = str(self._state.get("wx_cookie") or self.settings.mp_wx_cookie or "").strip()
        token = str(self._state.get("wx_token") or self.settings.mp_wx_token or "").strip()
        freq_until = int(self._state.get("wx_freq_until") or 0)
        return {
            "configured": bool(cookie and token),
            "freq_until": freq_until if freq_until > _now() else 0,
        }

    def wx_save(self, cookie: str, token: str) -> dict:
        cookie = cookie.strip()
        token = token.strip()
        if cookie:
            self._state["wx_cookie"] = cookie
        if token:
            self._state["wx_token"] = token
        self._state["wx_freq_until"] = 0
        self._save_state()
        return self.wx_status()

    async def _wx_fakeid(self, mp_id: str, acc: dict, client: WxMpClient) -> str:
        fakeid = str(acc.get("wx_fakeid") or "")
        if fakeid:
            return fakeid
        name = str(acc.get("name") or "").strip()
        if not name:
            return ""
        result = await client.search_biz(name)
        fakeid = ""
        for p in result:
            if str(p.get("nickname") or "").strip() == name:
                fakeid = str(p.get("fakeid") or "")
                break
        if not fakeid and result:
            fakeid = str(result[0].get("fakeid") or "")
        if fakeid:
            acc["wx_fakeid"] = fakeid
            self._save_state()
        return fakeid

    async def _sync_account_wx(
        self, mp_id: str, acc: dict, existing: list[dict], max_items: int
    ) -> list[tuple[int, str]] | None:
        """微信读书列表 + cover 全挂时的最后兜底：公众平台 appmsg 拉最新几篇。

        失败一律返回 None（交回全局退避），成功返回新增文章列表。
        """
        client = self._wx_client()
        if client is None:
            return None
        if _now() < int(self._state.get("wx_freq_until") or 0):
            return None
        try:
            fakeid = await self._wx_fakeid(mp_id, acc, client)
            if not fakeid:
                logger.info("mp wx fallback: no fakeid for %s", mp_id)
                return None
            items = await client.list_articles(fakeid, page=0)
        except WxFreqLimited:
            self._state["wx_freq_until"] = _now() + 3600
            self._save_state()
            return None
        except (WxSessionExpired, MPError) as exc:
            logger.info("mp wx fallback failed %s: %s", mp_id, exc)
            if isinstance(exc, WxSessionExpired):
                # 失效凭据清掉，避免每轮反复打失效会话
                self._state["wx_cookie"] = ""
                self._save_state()
            return None
        known = {str(a.get("id") or "") for a in existing}
        name = str(acc.get("name") or "")
        avatar = str(acc.get("avatar") or "")
        fresh = [a for a in items if a["id"] not in known]
        if not fresh:
            acc["last_error"] = ""
            acc["last_sync_at"] = _now()
            self._save_state()
            return []
        for a in fresh:
            a["mp_id"] = mp_id
            a["mp_name"] = name
            logger.info("mp wx fallback: new article %s (%s)", a["id"], a["title"][:20])
        return self._finalize_account_articles(mp_id, acc, name, avatar, fresh, existing, max_items)

    async def _get_wx_content(self, article_id: str, *, schedule_next: bool) -> dict:
        """公众平台通道正文：直接抓文章公开页，不消耗微信读书任何额度。"""
        path = self._content_path(article_id)
        cached = self._read_json(path)
        if cached and isinstance(cached.get("blocks"), list) and cached["blocks"]:
            meta = self._find_article(article_id)
            if meta:
                cached["title"] = meta.get("title") or cached.get("title") or ""
                cached["mp_name"] = meta.get("mp_name") or cached.get("mp_name") or ""
            return cached
        meta = self._find_article(article_id)
        link = str(meta.get("link") or "")
        if not link:
            raise MPError("该文章缺少公开链接")
        client = self._wx_client()
        if client is None:
            raise MPError("公众平台通道未配置，请在管理页粘贴 Cookie")
        await self._pace()
        html_text = await client.fetch_article_html(link)
        if not html_text or len(html_text) < 60:
            raise MPError("微信文章页面抓取失败（可能触发环境校验，稍后再试）")
        blocks, _imgs = clean.parse_article_html(html_text)
        if not blocks:
            raise MPError("正文解析为空")
        blocks = await self._cache_images(article_id, blocks)
        result = {
            "id": article_id,
            "mp_id": str(meta.get("mp_id") or ""),
            "mp_name": str(meta.get("mp_name") or ""),
            "title": str(meta.get("title") or ""),
            "cover": self._article_cover_url(str(meta.get("cover") or ""), article_id),
            "published_at": int(meta.get("published_at") or 0),
            "source_url": link,
            "blocks": blocks,
            "fetched_at": _now(),
        }
        _atomic_write(path, json.dumps(result, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))
        if schedule_next:
            self._schedule_prefetch_next(article_id, mp_id=str(meta.get("mp_id") or ""))
        return result

    async def wx_backfill(self, mp_id: str, pages: int) -> dict:
        """历史回补：用公众平台接口慢速翻页补文章列表（只入列表，不抓正文）。"""
        client = self._wx_client()
        if client is None:
            raise MPError("公众平台通道未配置，请在管理页粘贴 Cookie")
        if _now() < int(self._state.get("wx_freq_until") or 0):
            retry = int(self._state.get("wx_freq_until") or 0) - _now()
            raise MPRateLimited(f"公众平台频控冷却中，约 {max(1, retry // 60)} 分钟后可再试", retry_after=retry)
        acc = self._state["accounts"].get(mp_id)
        if not isinstance(acc, dict):
            raise MPError("未关注的公众号")
        fakeid = await self._wx_fakeid(mp_id, acc, client)
        if not fakeid:
            raise MPError(f"搜索不到公众号「{acc.get('name')}」，请在公众平台后台确认名称")
        index = self._load_index(mp_id)
        existing = [a for a in (index.get("articles") or []) if isinstance(a, dict)]
        known = {str(a.get("id") or "") for a in existing}
        pages = max(1, min(20, pages))
        added = 0
        scanned = 0
        for page in range(pages):
            try:
                items = await client.list_articles(fakeid, page=page)
            except WxFreqLimited:
                self._state["wx_freq_until"] = _now() + 3600
                self._save_state()
                break
            if not items:
                break
            scanned += len(items)
            fresh = [a for a in items if a["id"] not in known]
            for a in fresh:
                known.add(a["id"])
            if fresh:
                self._finalize_account_articles(
                    mp_id,
                    acc,
                    str(acc.get("name") or ""),
                    str(acc.get("avatar") or ""),
                    fresh,
                    existing,
                    self.settings.mp_articles_per_account,
                )
                existing = [a for a in (self._load_index(mp_id).get("articles") or []) if isinstance(a, dict)]
                added += len(fresh)
            if page + 1 < pages:
                await asyncio.sleep(3.0)
        return {"added": added, "scanned": scanned, "pages": pages, "freq_until": int(self._state.get("wx_freq_until") or 0)}

    def request_sync(self) -> bool:
        if self._sync_task is not None and not self._sync_task.done():
            return False
        self._sync_task = asyncio.create_task(self._sync_bg())
        return True

    async def _sync_bg(self) -> None:
        try:
            await self.sync(manual=True)
        except Exception as exc:  # noqa: BLE001
            logger.info("mp manual sync failed: %s", exc)

    # ------------------------------------------------------------------ reads
    def get_articles(self, mp_id: str, *, limit: int = 50, before: int | None = None) -> dict:
        mp_id = protocol.check_mp_id(mp_id)
        index = self._load_index(mp_id)
        articles = [a for a in (index.get("articles") or []) if isinstance(a, dict)]
        if before:
            articles = [a for a in articles if int(a.get("published_at") or 0) < int(before)]
        try:
            limit = max(1, min(100, int(limit or 50)))
        except (TypeError, ValueError):
            limit = 50
        items = [
            {
                "id": str(a.get("id") or ""),
                "mp_id": mp_id,
                "mp_name": a.get("mp_name") or index.get("name") or "",
                "title": a.get("title") or "",
                "cover": self._article_cover_url(str(a.get("cover") or ""), str(a.get("id") or "")),
                "published_at": int(a.get("published_at") or 0),
                "read_num": int(a.get("read_num") or 0),
                "like_num": int(a.get("like_num") or 0),
            }
            for a in articles[:limit]
        ]
        return {
            "mp_id": mp_id,
            "name": index.get("name") or "",
            "synced_at": int(index.get("synced_at") or 0),
            "total": len(articles),
            "articles": items,
        }

    def latest(self, *, limit: int = 50) -> dict:
        try:
            limit = max(1, min(100, int(limit or 50)))
        except (TypeError, ValueError):
            limit = 50
        merged: list[dict] = []
        for acc in self._state["accounts"].values():
            if not isinstance(acc, dict) or not acc.get("subscribed", True):
                continue
            mp_id = str(acc.get("mp_id") or "")
            if not mp_id:
                continue
            index = self._load_index(mp_id)
            for art in index.get("articles") or []:
                if not isinstance(art, dict):
                    continue
                merged.append(
                    {
                        "id": str(art.get("id") or ""),
                        "mp_id": mp_id,
                        "mp_name": art.get("mp_name") or index.get("name") or acc.get("name") or "",
                        "title": art.get("title") or "",
                        "cover": self._article_cover_url(str(art.get("cover") or ""), str(art.get("id") or "")),
                        "published_at": int(art.get("published_at") or 0),
                        "read_num": int(art.get("read_num") or 0),
                        "like_num": int(art.get("like_num") or 0),
                    }
                )
        merged.sort(key=lambda a: (-a["published_at"], a["id"]))
        return {"articles": merged[:limit]}

    def _find_article(self, article_id: str) -> dict:
        if article_id.startswith("wx-"):
            # 公众平台通道文章：没有 reviewId 结构，遍历各号索引查找
            for path in sorted(self.articles_dir.glob("*.json")):
                data = self._read_json(path)
                for art in data.get("articles") or []:
                    if isinstance(art, dict) and art.get("id") == article_id:
                        return {**art, "mp_name": art.get("mp_name") or data.get("name") or ""}
            return {}
        mp_id = protocol.mp_id_from_review(article_id)
        if not mp_id:
            return {}
        index = self._load_index(mp_id)
        for art in index.get("articles") or []:
            if isinstance(art, dict) and art.get("id") == article_id:
                return {**art, "mp_name": art.get("mp_name") or index.get("name") or ""}
        return {}

    # ------------------------------------------------------------------ content
    async def get_content(self, article_id: str, *, schedule_next: bool = True) -> dict:
        if article_id.startswith("wx-"):
            return await self._get_wx_content(article_id, schedule_next=schedule_next)
        article_id = protocol.check_review_id(article_id)
        path = self._content_path(article_id)
        cached = self._read_json(path)
        if cached and isinstance(cached.get("blocks"), list) and cached["blocks"]:
            meta = self._find_article(article_id)
            if meta:
                cached["title"] = meta.get("title") or cached.get("title") or ""
                cached["mp_name"] = meta.get("mp_name") or cached.get("mp_name") or ""
                if meta.get("cover"):
                    cached["cover"] = self._article_cover_url(str(meta.get("cover")), article_id)
            return cached

        now = _now()
        if now < self._content_cooldown_until:
            retry = self._content_cooldown_until - now
            raise MPRateLimited(f"正文接口风控冷却中，约 {max(1, retry // 60)} 分钟后自动恢复", retry_after=retry)
        lock = self._content_locks.setdefault(article_id, asyncio.Lock())
        async with lock:
            cached = self._read_json(path)
            if cached and isinstance(cached.get("blocks"), list) and cached["blocks"]:
                return cached
            meta = self._find_article(article_id)
            mp_id = protocol.mp_id_from_review(article_id)
            try:
                doc = await self._get(f"/web/mp/content?reviewId={url_encode(article_id)}")
            except MPRateLimited:
                # 正文被拦时避免固件每次点开都打一次上游：30 分钟正文冷却，成功即清零
                self._content_cooldown_until = _now() + 30 * 60
                raise
            self._content_cooldown_until = 0
            html_text = protocol.extract_content_html(doc)
            if not html_text or len(html_text) < 60:
                raise MPError("正文为空（可能未被微信读书收录或已删除）")
            blocks, _images = clean.parse_article_html(html_text)
            if not blocks:
                raise MPError("正文解析为空")
            blocks = await self._cache_images(article_id, blocks)
            result = {
                "id": article_id,
                "mp_id": mp_id,
                "mp_name": meta.get("mp_name") or "",
                "title": meta.get("title") or "",
                "cover": self._article_cover_url(str(meta.get("cover") or ""), article_id),
                "published_at": int(meta.get("published_at") or 0),
                "source_url": protocol.extract_canonical_url(html_text),
                "blocks": blocks,
                "fetched_at": _now(),
            }
            _atomic_write(path, json.dumps(result, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))
            if schedule_next:
                self._schedule_prefetch_next(article_id)
            return result

    async def _prefetch_contents(self, items: list[tuple[int, str]]) -> None:
        """同步轮顺带预抓新文章正文：新文章发布后最多一个同步周期即可离线可读。"""
        cap = max(0, int(self.settings.mp_prefetch_per_round or 0))
        if cap == 0 or not items:
            return
        ids = [aid for _, aid in sorted(items, key=lambda x: (-x[0], x[1]))[:cap]]
        done = 0
        for aid in ids:
            if _now() < self._content_cooldown_until:
                break
            try:
                await self.get_content(aid, schedule_next=False)
                done += 1
            except MPRateLimited:
                break
            except Exception as exc:  # noqa: BLE001
                logger.info("mp prefetch skip %s…: %s", aid[:36], exc)
        if done:
            logger.info("mp prefetch done: %d/%d", done, len(ids))

    def _schedule_prefetch_next(self, article_id: str, mp_id: str = "") -> None:
        """点开一篇成功后，后台预取同号接下来几篇（往下翻方向），连读秒开。"""
        n = max(0, int(self.settings.mp_prefetch_next or 0))
        if n == 0 or _now() < self._content_cooldown_until:
            return
        for task in list(self._bg_tasks):
            if task.done():
                self._bg_tasks.discard(task)
        if self._bg_tasks:
            return
        if not mp_id:
            mp_id = protocol.mp_id_from_review(article_id)
        if not mp_id:
            return
        ids = self._next_uncached(mp_id, article_id, n)
        if not ids:
            return

        async def run() -> None:
            for aid in ids:
                if _now() < self._content_cooldown_until:
                    return
                try:
                    await self.get_content(aid, schedule_next=False)
                except MPRateLimited:
                    return
                except Exception as exc:  # noqa: BLE001
                    logger.info("mp prefetch-next skip %s…: %s", aid[:36], exc)

        self._bg_tasks.add(asyncio.get_running_loop().create_task(run()))

    def _next_uncached(self, mp_id: str, article_id: str, n: int) -> list[str]:
        index = self._load_index(mp_id)
        arts = [a for a in (index.get("articles") or []) if isinstance(a, dict)]
        pos = next((i for i, a in enumerate(arts) if a.get("id") == article_id), -1)
        if pos < 0:
            return []
        out: list[str] = []
        for a in arts[pos + 1 :]:
            if len(out) >= n:
                break
            aid = str(a.get("id") or "")
            if not aid:
                continue
            cached = self._read_json(self._content_path(aid))
            if cached and isinstance(cached.get("blocks"), list) and cached["blocks"]:
                continue
            out.append(aid)
        return out

    def _read_json(self, path: Path) -> dict:
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except Exception:
            return {}
        return data if isinstance(data, dict) else {}

    async def _cache_images(self, article_id: str, blocks: list[dict]) -> list[dict]:
        limit = self.settings.mp_max_images_per_article
        out: list[dict] = []
        index = 0
        for block in blocks:
            if block.get("type") != "image":
                out.append(block)
                continue
            if limit <= 0 or index >= limit:
                continue
            image = block.get("image") or {}
            url = str(image.get("url") or "")
            data = await self._download_image(url)
            if not data:
                continue
            processed, width, height = await asyncio.to_thread(
                _process_image, data, self.settings.mp_image_width, self.settings.mp_image_max_kb
            )
            dest = self.images_dir / f"{article_id}_{index}.jpg"
            _atomic_write(dest, processed)
            out.append(
                {
                    "type": "image",
                    "image": {
                        "url": f"{self._base_url()}/api/mp/img/{article_id}/{index}",
                        "w": width,
                        "h": height,
                    },
                }
            )
            index += 1
        return out

    def image_path(self, article_id: str, index: str) -> Path:
        article_id = protocol.check_review_id(article_id)
        try:
            idx = int(index)
        except (TypeError, ValueError):
            raise MPError("图片序号不合法") from None
        if idx < 0 or idx >= max(1, self.settings.mp_max_images_per_article):
            raise MPError("图片序号不合法")
        path = self.images_dir / f"{article_id}_{idx}.jpg"
        if not path.is_file():
            raise FileNotFoundError("图片不存在")
        return path

    # ------------------------------------------------------------------ article thumb
    async def ensure_article_cover(self, article_id: str) -> Path:
        """列表/正文封面缩略图：下载原图 → 灰度限宽 → 落盘缓存。"""
        if not article_id.startswith("wx-"):
            article_id = protocol.check_review_id(article_id)
        path = self.covers_dir / f"thumb_{article_id}.jpg"
        if path.is_file() and path.stat().st_size > 0:
            return path
        lock = self._thumb_locks.setdefault(article_id, asyncio.Lock())
        async with lock:
            if path.is_file() and path.stat().st_size > 0:
                return path
            meta = self._find_article(article_id)
            url = str(meta.get("cover") or "")
            if not url:
                raise FileNotFoundError("封面不存在")
            data = await self._download_image(url)
            if not data:
                raise FileNotFoundError("封面下载失败")
            processed, _w, _h = await asyncio.to_thread(_process_image, data, 480, 120)
            _atomic_write(path, processed)
            return path

    # ------------------------------------------------------------------ avatar
    async def ensure_avatar(self, mp_id: str) -> Path | None:
        mp_id = protocol.check_mp_id(mp_id)
        path = self.covers_dir / f"{mp_id}.jpg"
        if path.is_file() and path.stat().st_size > 0:
            return path
        acc = self._state["accounts"].get(mp_id)
        if not isinstance(acc, dict):
            raise FileNotFoundError("未关注的公众号")
        url = str(acc.get("avatar") or "")
        if not url:
            try:
                cover = protocol.parse_cover(await self._get(f"/api/mp/cover?bookId={url_encode(mp_id)}"))
                url = cover.get("avatar") or ""
                if url:
                    acc["avatar"] = url
                    if cover.get("name") and not acc.get("name"):
                        acc["name"] = cover["name"]
                    self._save_state()
            except MPError as exc:
                logger.info("mp cover fallback failed %s: %s", mp_id, exc)
                return None
        if not url:
            return None
        data = await self._download_image(url)
        if not data:
            return None
        _atomic_write(path, _process_avatar(data))
        return path

    # ------------------------------------------------------------------ admin
    def clear_cache(self) -> dict:
        files = 0
        total = 0
        for folder in (self.content_dir, self.images_dir, self.covers_dir):
            if not folder.is_dir():
                continue
            for entry in folder.iterdir():
                if not entry.is_file():
                    continue
                try:
                    total += entry.stat().st_size
                    entry.unlink()
                    files += 1
                except OSError:
                    pass
        return {"files": files, "bytes": total}

    async def device_accounts(self) -> dict:
        """设备端账号页一次拿全：账号列表 + 冷却/同步状态。"""
        accounts = await self.accounts()
        cooldown_until = int(self._state.get("cooldown_until") or 0)
        now = _now()
        return {
            "accounts": accounts,
            "cooldown_until": cooldown_until if cooldown_until > now else 0,
            "last_sync_at": int(self._state.get("last_sync_at") or 0),
            "last_error": self._state.get("last_error") or "",
            "syncing": bool(self._sync_running),
        }

    async def status(self) -> dict:
        weread = get_weread_service()
        logged_in = bool(weread.client.logged_in)
        accounts: list[dict] = []
        try:
            accounts = await self.accounts()
        except MPSessionExpired:
            logged_in = False
        except Exception as exc:  # noqa: BLE001
            logger.info("mp status accounts failed: %s", exc)
        now = _now()
        cooldown_until = int(self._state.get("cooldown_until") or 0)
        return {
            "enabled": bool(self.settings.mp_enabled),
            "source": "weread",
            "logged_in": logged_in,
            "syncing": self._sync_running,
            "accounts": len([a for a in accounts if a.get("subscribed")]),
            "last_sync_at": int(self._state.get("last_sync_at") or 0),
            "cooldown_until": cooldown_until if cooldown_until > now else 0,
            "last_error": self._state.get("last_error") or "",
        }

    # ------------------------------------------------------------------ lifecycle
    async def start(self) -> None:
        if not self.settings.mp_enabled:
            return
        self._loop_task = asyncio.create_task(self._loop())

    async def stop(self) -> None:
        tasks = [t for t in (self._loop_task, self._sync_task) if t is not None and not t.done()]
        for task in tasks:
            task.cancel()
        for task in tasks:
            try:
                await task
            except (asyncio.CancelledError, Exception):  # noqa: BLE001
                pass
        self._loop_task = None
        self._sync_task = None

    async def _loop(self) -> None:
        try:
            await asyncio.sleep(15)
            interval = max(60, self.settings.mp_sync_interval_min * 60)
            while True:
                try:
                    await self.sync()
                except asyncio.CancelledError:
                    raise
                except Exception as exc:  # noqa: BLE001
                    logger.info("mp sync loop: %s", exc)
                sleep_s = interval
                cooldown_until = int(self._state.get("cooldown_until") or 0)
                now = _now()
                if cooldown_until > now:
                    # 冷却中：到点后尽快重试，不白等一整个同步周期
                    sleep_s = max(30, min(interval, cooldown_until - now + 5))
                await asyncio.sleep(sleep_s)
        except asyncio.CancelledError:
            return


_service: MpService | None = None


def get_mp_service() -> MpService:
    global _service
    if _service is None:
        _service = MpService()
    return _service


async def start_mp_service() -> None:
    await get_mp_service().start()


async def stop_mp_service() -> None:
    global _service
    if _service is not None:
        await _service.stop()

"""Pipeline: fetch -> select -> extract -> AI format -> images -> publish."""
from __future__ import annotations

import asyncio
import logging
import os
import shutil
import time
from dataclasses import dataclass
from datetime import datetime, timedelta
from zoneinfo import ZoneInfo

import httpx

from .ai_formatter import AIFormatter, fallback_content
from .config import Settings, get_settings
from .extractor import ExtractedArticle, extract_article
from .fetcher import FeedArticle, fetch_all
from .images import fetch_and_store_image
from .models import (
    LIMIT_CAPTION,
    LIMIT_CATEGORY,
    LIMIT_DIGEST,
    LIMIT_LIST_COUNT,
    LIMIT_LIST_ITEM,
    LIMIT_SOURCE,
    LIMIT_TEXT_H,
    LIMIT_TEXT_P,
    LIMIT_TEXT_QUOTE,
    LIMIT_TITLE,
    LIMIT_URL,
    MAX_BLOCKS,
    MAX_FEED_BYTES,
    MAX_IMAGES_PER_ITEM,
    MAX_ITEMS,
    FeedBlock,
    FeedImage,
    FeedItem,
    NewsFeed,
    truncate_utf8,
)
from .selector import select_articles
from .store import init_db, record_run_end, record_run_start, save_edition

log = logging.getLogger("news.publisher")
_run_lock = asyncio.Lock()

_TEXT_LIMITS = {"p": LIMIT_TEXT_P, "h": LIMIT_TEXT_H, "quote": LIMIT_TEXT_QUOTE}


@dataclass
class _Prepared:
    article: FeedArticle
    extracted: ExtractedArticle
    content: dict
    ai_used: bool


def is_running() -> bool:
    return _run_lock.locked()


def _write_atomic(path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    with open(tmp, "wb") as handle:
        handle.write(data)
        handle.flush()
        os.fsync(handle.fileno())
    os.replace(tmp, path)


def _cleanup(settings: Settings, now: datetime) -> None:
    cutoff_date = (now - timedelta(days=settings.retention_days)).strftime("%Y-%m-%d")
    if settings.archive_dir.exists():
        for entry in settings.archive_dir.iterdir():
            if entry.is_dir() and len(entry.name) == 10 and entry.name < cutoff_date:
                shutil.rmtree(entry, ignore_errors=True)
    cutoff_ts = (now - timedelta(days=settings.retention_days)).timestamp()
    if settings.images_dir.exists():
        for file in settings.images_dir.iterdir():
            if not file.is_file():
                continue
            try:
                if file.stat().st_mtime < cutoff_ts:
                    file.unlink(missing_ok=True)
            except OSError:
                continue


async def _prepare_images(client: httpx.AsyncClient, settings: Settings, item_id: str, prep: _Prepared,
                          semaphore: asyncio.Semaphore) -> tuple[dict[int, FeedImage], FeedImage | None]:
    candidates = prep.extracted.candidates
    wanted: list[int] = []
    for block in prep.content["blocks"]:
        if block["type"] != "image":
            continue
        index = int(block["index"])
        if 0 <= index < len(candidates) and index not in wanted:
            wanted.append(index)
    wanted = wanted[:MAX_IMAGES_PER_ITEM]

    processed: dict[int, FeedImage] = {}
    cover: FeedImage | None = None
    async with semaphore:
        for order, index in enumerate(wanted):
            dest = settings.images_dir / f"{item_id}-{order}.jpg"
            size = await fetch_and_store_image(client, candidates[index].url, dest, settings,
                                               referer=prep.article.url)
            if size is None:
                continue
            image = FeedImage(url=f"{settings.public_base}/news/img/{dest.name}", w=size[0], h=size[1])
            processed[index] = image
            if cover is None:
                cover = image
        if cover is None and candidates:
            dest = settings.images_dir / f"{item_id}-cover.jpg"
            size = await fetch_and_store_image(client, candidates[0].url, dest, settings,
                                               referer=prep.article.url)
            if size is not None:
                cover = FeedImage(url=f"{settings.public_base}/news/img/{dest.name}", w=size[0], h=size[1])
    return processed, cover


def _build_blocks(content: dict, processed: dict[int, FeedImage]) -> list[FeedBlock]:
    blocks: list[FeedBlock] = []
    for raw in content["blocks"][:MAX_BLOCKS]:
        btype = raw.get("type")
        if btype in _TEXT_LIMITS:
            text = truncate_utf8(str(raw.get("text") or "").strip(), _TEXT_LIMITS[btype]).strip()
            if text:
                blocks.append(FeedBlock(type=btype, text=text))
        elif btype == "li":
            items = [truncate_utf8(str(x).strip(), LIMIT_LIST_ITEM).strip() for x in raw.get("items") or []]
            items = [x for x in items if x][:LIMIT_LIST_COUNT]
            if items:
                blocks.append(FeedBlock(type="li", items=items))
        elif btype == "image":
            try:
                image = processed.get(int(raw.get("index")))
            except (TypeError, ValueError):
                image = None
            if image is None:
                continue
            caption = truncate_utf8(str(raw.get("caption") or "").strip(), LIMIT_CAPTION).strip()
            blocks.append(FeedBlock(type="image", url=image.url, caption=caption or None))
    return blocks


async def _build_feed(settings: Settings, tz: ZoneInfo, date: str, updated_at: str, summary: dict) -> NewsFeed:
    timeout = httpx.Timeout(settings.fetch_timeout_s, connect=5.0)
    headers = {"User-Agent": settings.user_agent}
    async with httpx.AsyncClient(timeout=timeout, follow_redirects=True, headers=headers) as client:
        raw_articles, bundle = await fetch_all(settings)
        summary["fetch_errors"] = list(bundle.errors)
        summary["fetched"] = len(raw_articles)
        selected = select_articles(raw_articles, bundle.quotas, settings.max_items)
        if not selected:
            raise RuntimeError("no articles selected")
        summary["selected"] = len(selected)

        extract_sem = asyncio.Semaphore(settings.extract_concurrency)

        async def _extract(article):
            async with extract_sem:
                return await extract_article(client, article, settings)

        extracted_results = await asyncio.gather(*[_extract(a) for a in selected], return_exceptions=True)
        extracted: list[ExtractedArticle] = []
        for article, result in zip(selected, extracted_results):
            if isinstance(result, BaseException):
                log.warning("extract failed url=%s error=%s", article.url, result)
                continue
            if result.body.strip():
                extracted.append(result)
        if not extracted:
            raise RuntimeError("no article body extracted")

        formatter = AIFormatter(settings, client)
        ai_sem = asyncio.Semaphore(settings.ai_concurrency)

        async def _format(ext):
            async with ai_sem:
                content, ai_used = await formatter.format(ext.article, ext.body, ext.candidates)
                return content, ai_used

        format_results = await asyncio.gather(*[_format(e) for e in extracted], return_exceptions=True)
        prepared: list[_Prepared] = []
        for ext, result in zip(extracted, format_results):
            if isinstance(result, BaseException):
                log.warning("format failed url=%s error=%s", ext.article.url, result)
                content, ai_used = fallback_content(ext.article, ext.body, bool(ext.candidates)), False
            else:
                content, ai_used = result
            if any(block.get("type") != "image" for block in content.get("blocks", [])):
                prepared.append(_Prepared(article=ext.article, extracted=ext, content=content, ai_used=ai_used))

        if len(prepared) < 3:
            raise RuntimeError(f"too few usable items: {len(prepared)}")
        prepared = prepared[: settings.max_items]

        image_sem = asyncio.Semaphore(settings.image_concurrency)
        items: list[FeedItem] = []
        ai_items = 0
        for index, prep in enumerate(prepared):
            item_id = f"{date.replace('-', '')}-{index + 1:02d}"
            processed, cover = await _prepare_images(client, settings, item_id, prep, image_sem)
            blocks = _build_blocks(prep.content, processed)
            if not blocks:
                continue
            title = truncate_utf8(str(prep.content.get("title") or prep.article.title), LIMIT_TITLE).strip()
            if not title:
                continue
            published_at = None
            if prep.article.published_at is not None:
                published_at = prep.article.published_at.astimezone(tz).isoformat(timespec="seconds")
            items.append(
                FeedItem(
                    id=item_id,
                    title=title,
                    source=truncate_utf8(prep.article.source, LIMIT_SOURCE).strip() or "未知来源",
                    category=truncate_utf8(prep.article.category or "要闻", LIMIT_CATEGORY).strip() or "要闻",
                    published_at=published_at,
                    url=truncate_utf8(prep.article.url, LIMIT_URL).strip() or None,
                    digest=truncate_utf8(str(prep.content.get("digest") or ""), LIMIT_DIGEST).strip(),
                    cover=cover,
                    blocks=blocks,
                )
            )
            if prep.ai_used:
                ai_items += 1

        if len(items) < 3:
            raise RuntimeError(f"too few items after build: {len(items)}")
        summary["ai_items"] = ai_items
        summary["fallback_items"] = len(items) - ai_items
        return NewsFeed(date=date, updated_at=updated_at, items=items[:MAX_ITEMS])


async def run_pipeline(trigger: str = "manual") -> dict:
    settings = get_settings()
    if _run_lock.locked():
        return {"status": "busy"}
    async with _run_lock:
        started = time.monotonic()
        tz = ZoneInfo(settings.tz)
        now = datetime.now(tz)
        date = now.strftime("%Y-%m-%d")
        updated_at = now.isoformat(timespec="seconds")
        for directory in (settings.data_dir, settings.images_dir, settings.archive_dir, settings.out_dir):
            directory.mkdir(parents=True, exist_ok=True)
        init_db(settings.db_path)
        run_id = record_run_start(settings.db_path, trigger, updated_at)
        summary: dict = {"status": "error", "trigger": trigger, "date": date, "ai_enabled": settings.ai_enabled}
        try:
            feed = await _build_feed(settings, tz, date, updated_at, summary)
            while True:
                payload = feed.model_dump_json(exclude_none=True).encode("utf-8")
                if len(payload) <= MAX_FEED_BYTES or len(feed.items) <= 3:
                    break
                feed = feed.model_copy(update={"items": feed.items[:-1]})
                log.warning("feed exceeded limit, dropping trailing item; items=%d", len(feed.items))
            if len(payload) > MAX_FEED_BYTES:
                raise RuntimeError(f"feed too large: {len(payload)} bytes")
            _write_atomic(settings.today_json, payload)
            _write_atomic(settings.archive_dir / date / "today.json", payload)
            save_edition(settings.db_path, date, updated_at, len(feed.items), str(settings.today_json),
                         [item.model_dump() for item in feed.items])
            _cleanup(settings, now)
            summary.update(status="ok", items=len(feed.items), bytes=len(payload),
                           duration_s=round(time.monotonic() - started, 2))
            finished_at = datetime.now(tz).isoformat(timespec="seconds")
            record_run_end(settings.db_path, run_id, "ok", finished_at, summary=summary)
            log.info("run ok date=%s items=%d ai=%d fallback=%d bytes=%d duration=%.1fs", date, len(feed.items),
                     summary.get("ai_items", 0), summary.get("fallback_items", 0), len(payload),
                     time.monotonic() - started)
            return summary
        except Exception as exc:  # noqa: BLE001 - previous edition stays published
            log.exception("run failed trigger=%s error=%s", trigger, exc)
            summary["error"] = str(exc)
            finished_at = datetime.now(tz).isoformat(timespec="seconds")
            record_run_end(settings.db_path, run_id, "error", finished_at, error=str(exc), summary=summary)
            return summary

"""Pipeline: fetch -> select -> extract -> tiered AI format -> images -> publish -> prune."""
from __future__ import annotations

import asyncio
import json
import logging
import math
import os
import re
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
from .images import fetch_image_bytes, store_image_variant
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
    MAX_INDEX_BYTES,
    V1_MAX_ITEMS,
    ArticleDetail,
    ArchiveEntry,
    ArchiveList,
    CategoryCount,
    FeedBlock,
    FeedImage,
    FeedItem,
    IndexItem,
    NewsFeed,
    NewsIndex,
    truncate_utf8,
)
from .selector import select_articles
from .store import init_db, purge_before, record_run_end, record_run_start, save_edition

log = logging.getLogger("news.publisher")
_run_lock = asyncio.Lock()

_TEXT_LIMITS = {"p": LIMIT_TEXT_P, "h": LIMIT_TEXT_H, "quote": LIMIT_TEXT_QUOTE}
_DATE_DIR_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
_THUMB_ASPECT = 4 / 3  # list thumbnails are cropped to 4:3 (180x135 on the e-ink list)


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


def _cutoff_date(now: datetime, archive_days: int) -> str:
    """Keep today plus the previous (archive_days - 1) days."""
    return (now - timedelta(days=max(0, archive_days - 1))).strftime("%Y-%m-%d")


def _prune(settings: Settings, now: datetime) -> None:
    """Delete archives, article files, images and DB rows older than the retention window."""
    cutoff = _cutoff_date(now, settings.archive_days)
    compact_cutoff = cutoff.replace("-", "")
    try:
        if settings.archive_dir.exists():
            for entry in settings.archive_dir.iterdir():
                if entry.is_dir() and _DATE_DIR_RE.match(entry.name) and entry.name < cutoff:
                    shutil.rmtree(entry, ignore_errors=True)
        for directory in (settings.articles_dir, settings.images_dir):
            if not directory.exists():
                continue
            for file in directory.iterdir():
                if not file.is_file():
                    continue
                prefix = file.name[:8]
                if len(prefix) == 8 and prefix.isdigit() and prefix < compact_cutoff:
                    file.unlink(missing_ok=True)
        purge_before(settings.db_path, cutoff)
    except Exception:  # noqa: BLE001 - pruning must never break publishing
        log.warning("prune failed cutoff=%s", cutoff, exc_info=True)


def _write_archive(settings: Settings) -> None:
    entries: list[ArchiveEntry] = []
    if settings.archive_dir.exists():
        for entry in sorted(settings.archive_dir.iterdir(), reverse=True):
            if not entry.is_dir() or not _DATE_DIR_RE.match(entry.name):
                continue
            try:
                data = json.loads((entry / "index.json").read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            entries.append(
                ArchiveEntry(
                    date=entry.name,
                    updated_at=str(data.get("updated_at") or ""),
                    total=int(data.get("total") or 0),
                )
            )
    entries = entries[: settings.archive_days]
    _write_atomic(
        settings.archive_json,
        ArchiveList(dates=entries).model_dump_json(exclude_none=True).encode("utf-8"),
    )


def _estimate_read_min(blocks: list[FeedBlock]) -> int:
    chars = 0
    for block in blocks:
        if block.type in ("p", "h", "quote") and block.text:
            chars += len(block.text)
        elif block.type == "li" and block.items:
            chars += sum(len(part) for part in block.items)
    if chars <= 0:
        return 1
    return max(1, min(9, math.ceil(chars / 300)))


async def _prepare_images(client: httpx.AsyncClient, settings: Settings, item_id: str, prep: _Prepared,
                          semaphore: asyncio.Semaphore) -> tuple[dict[int, FeedImage], FeedImage | None, FeedImage | None]:
    """Download candidates once; produce article images (640w) and a 4:3 list thumbnail (320w)."""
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
    thumb: FeedImage | None = None
    thumb_dest = settings.images_dir / f"{item_id}-thumb.jpg"

    async def _make_thumb(data: bytes) -> FeedImage | None:
        size = await asyncio.to_thread(
            store_image_variant, data, thumb_dest, settings.thumb_width, settings.thumb_max_kb, _THUMB_ASPECT
        )
        if size is None:
            return None
        return FeedImage(url=f"{settings.public_base}/news/img/{thumb_dest.name}", w=size[0], h=size[1])

    async with semaphore:
        for order, index in enumerate(wanted):
            data = await fetch_image_bytes(client, candidates[index].url, referer=prep.article.url)
            if data is None:
                continue
            dest = settings.images_dir / f"{item_id}-{order}.jpg"
            size = await asyncio.to_thread(
                store_image_variant, data, dest, settings.image_width, settings.image_max_kb
            )
            if size is None:
                continue
            image = FeedImage(url=f"{settings.public_base}/news/img/{dest.name}", w=size[0], h=size[1])
            processed[index] = image
            if cover is None:
                cover = image
                thumb = await _make_thumb(data)
        if thumb is None and candidates:
            # No usable block image (e.g. AI kept text only) but the article had a lead image:
            # still expose a list thumbnail so the feed row is not blank.
            data = await fetch_image_bytes(client, candidates[0].url, referer=prep.article.url)
            if data is not None:
                thumb = await _make_thumb(data)
    return processed, cover, thumb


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

        # Tiered formatting: only the top ai_max_items by score go through the LLM,
        # the rest use the deterministic fallback so a 120-item edition stays cheap and fast.
        formatter = AIFormatter(settings, client)
        ai_sem = asyncio.Semaphore(settings.ai_concurrency)
        ai_quota = min(settings.ai_max_items, len(extracted)) if settings.ai_enabled else 0
        ranked = sorted(extracted, key=lambda e: e.article.score, reverse=True)
        ai_eligible = {id(e) for e in ranked[:ai_quota]}

        async def _format(ext: ExtractedArticle):
            if id(ext) not in ai_eligible:
                return fallback_content(ext.article, ext.body, bool(ext.candidates)), False
            async with ai_sem:
                return await formatter.format(ext.article, ext.body, ext.candidates)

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
        summary["ai_eligible"] = ai_quota

        compact_date = date.replace("-", "")
        image_sem = asyncio.Semaphore(settings.image_concurrency)
        items: list[FeedItem] = []
        ai_items = 0
        for prep in prepared:
            item_id = f"{compact_date}-{len(items) + 1:03d}"
            processed, cover, thumb = await _prepare_images(client, settings, item_id, prep, image_sem)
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
                    read_min=_estimate_read_min(blocks),
                    ai=prep.ai_used,
                    thumb=thumb,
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
        return NewsFeed(date=date, updated_at=updated_at, items=items)


def _build_index(feed: NewsFeed) -> NewsIndex:
    items = [
        IndexItem(
            id=item.id,
            title=item.title,
            source=item.source,
            category=item.category,
            published_at=item.published_at,
            digest=item.digest,
            read_min=item.read_min,
            ai=item.ai,
            thumb=item.thumb,
        )
        for item in feed.items
    ]
    counts: dict[str, int] = {}
    for item in items:
        counts[item.category] = counts.get(item.category, 0) + 1
    return NewsIndex(
        date=feed.date,
        updated_at=feed.updated_at,
        total=len(items),
        categories=[CategoryCount(name=name, count=count) for name, count in counts.items()],
        items=items,
    )


def _index_payload(feed: NewsFeed) -> bytes:
    index = _build_index(feed)
    while True:
        payload = index.model_dump_json(exclude_none=True).encode("utf-8")
        if len(payload) <= MAX_INDEX_BYTES or len(index.items) <= 3:
            break
        kept = index.items[: max(3, len(index.items) - max(1, len(index.items) // 10))]
        counts: dict[str, int] = {}
        for item in kept:
            counts[item.category] = counts.get(item.category, 0) + 1
        index = index.model_copy(
            update={
                "items": kept,
                "total": len(kept),
                "categories": [CategoryCount(name=k, count=v) for k, v in counts.items()],
            }
        )
        log.warning("index exceeded limit, dropping trailing items; items=%d", len(index.items))
    if len(payload) > MAX_INDEX_BYTES:
        raise RuntimeError(f"index too large: {len(payload)} bytes")
    return payload


def _article_detail(item: FeedItem) -> ArticleDetail:
    return ArticleDetail(
        id=item.id,
        title=item.title,
        source=item.source,
        category=item.category,
        published_at=item.published_at,
        url=item.url,
        digest=item.digest,
        read_min=item.read_min,
        ai=item.ai,
        cover=item.cover,
        blocks=item.blocks,
    )


def _publish(settings: Settings, feed: NewsFeed, now: datetime) -> dict:
    """Write v1 today.json (compat), v2 index/articles/archive, DB rows, then prune old editions."""
    # v1 compatibility feed: first 30 items, hard byte cap.
    v1_feed = NewsFeed(date=feed.date, updated_at=feed.updated_at, items=feed.items[:V1_MAX_ITEMS])
    while True:
        v1_payload = v1_feed.model_dump_json(exclude_none=True).encode("utf-8")
        if len(v1_payload) <= MAX_FEED_BYTES or len(v1_feed.items) <= 3:
            break
        v1_feed = v1_feed.model_copy(update={"items": v1_feed.items[:-1]})
        log.warning("feed exceeded limit, dropping trailing item; items=%d", len(v1_feed.items))
    if len(v1_payload) > MAX_FEED_BYTES:
        raise RuntimeError(f"feed too large: {len(v1_payload)} bytes")

    index_payload = _index_payload(feed)
    date = feed.date

    _write_atomic(settings.index_json, index_payload)
    _write_atomic(settings.archive_dir / date / "index.json", index_payload)
    _write_atomic(settings.today_json, v1_payload)
    _write_atomic(settings.archive_dir / date / "today.json", v1_payload)

    settings.articles_dir.mkdir(parents=True, exist_ok=True)
    for item in feed.items:
        detail = _article_detail(item)
        _write_atomic(
            settings.articles_dir / f"{item.id}.json",
            detail.model_dump_json(exclude_none=True).encode("utf-8"),
        )

    save_edition(
        settings.db_path,
        date,
        feed.updated_at,
        len(feed.items),
        str(settings.index_json),
        [item.model_dump() for item in feed.items],
    )
    _prune(settings, now)
    _write_archive(settings)
    return {"index_bytes": len(index_payload), "today_bytes": len(v1_payload)}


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
        for directory in (settings.data_dir, settings.images_dir, settings.archive_dir,
                          settings.articles_dir, settings.out_dir):
            directory.mkdir(parents=True, exist_ok=True)
        init_db(settings.db_path)
        run_id = record_run_start(settings.db_path, trigger, updated_at)
        summary: dict = {"status": "error", "trigger": trigger, "date": date, "ai_enabled": settings.ai_enabled}
        try:
            feed = await _build_feed(settings, tz, date, updated_at, summary)
            sizes = _publish(settings, feed, now)
            summary.update(
                status="ok",
                items=len(feed.items),
                bytes=sizes["index_bytes"],
                today_bytes=sizes["today_bytes"],
                duration_s=round(time.monotonic() - started, 2),
            )
            finished_at = datetime.now(tz).isoformat(timespec="seconds")
            record_run_end(settings.db_path, run_id, "ok", finished_at, summary=summary)
            log.info(
                "run ok date=%s items=%d ai=%d fallback=%d index_bytes=%d duration=%.1fs",
                date, len(feed.items), summary.get("ai_items", 0), summary.get("fallback_items", 0),
                sizes["index_bytes"], time.monotonic() - started,
            )
            return summary
        except Exception as exc:  # noqa: BLE001 - previous edition stays published
            log.exception("run failed trigger=%s error=%s", trigger, exc)
            summary["error"] = str(exc)
            finished_at = datetime.now(tz).isoformat(timespec="seconds")
            record_run_end(settings.db_path, run_id, "error", finished_at, error=str(exc), summary=summary)
            return summary

"""RSS fetching and source configuration."""
from __future__ import annotations

import asyncio
import calendar
import html
import logging
import re
from dataclasses import dataclass, field
from datetime import datetime, timedelta, timezone
from pathlib import Path
from urllib.parse import urljoin

import feedparser
import httpx
import yaml
from bs4 import BeautifulSoup

from .config import Settings

log = logging.getLogger("news.fetcher")
_WS_RE = re.compile(r"\s+")


@dataclass
class FeedArticle:
    title: str
    url: str
    source: str
    category: str
    weight: float = 1.0
    published_at: datetime | None = None
    summary: str = ""
    image_hint: str | None = None
    score: float = 0.0
    id: str = ""


@dataclass
class SourceSpec:
    name: str
    category: str
    weight: float
    rss_url: str
    limit: int


@dataclass
class SourceBundle:
    sources: list[SourceSpec] = field(default_factory=list)
    quotas: dict[str, dict[str, int]] = field(default_factory=dict)
    errors: list[str] = field(default_factory=list)


def _clean_text(fragment: str | None) -> str:
    if not fragment:
        return ""
    text = BeautifulSoup(fragment, "html.parser").get_text(" ", strip=True)
    return _WS_RE.sub(" ", html.unescape(text)).strip()


def _clean_title(title: str) -> str:
    return _WS_RE.sub(" ", html.unescape(title or "")).strip()


def _published(entry: dict) -> datetime | None:
    for key in ("published_parsed", "updated_parsed", "created_parsed"):
        parsed = entry.get(key)
        if parsed:
            try:
                return datetime.fromtimestamp(calendar.timegm(parsed), tz=timezone.utc)
            except (OverflowError, ValueError):
                continue
    return None


def _image_hint(entry: dict, base_url: str) -> str | None:
    for media in entry.get("media_content") or []:
        url = media.get("url")
        if url and url.startswith(("http://", "https://")):
            return url
    for enclosure in entry.get("enclosures") or []:
        url = enclosure.get("href") or enclosure.get("url")
        mime = enclosure.get("type") or ""
        if url and (mime.startswith("image/") or url.lower().endswith((".jpg", ".jpeg", ".png", ".webp"))):
            return urljoin(base_url, url)
    html_summary = entry.get("summary") or entry.get("description") or ""
    if "<img" in html_summary:
        soup = BeautifulSoup(html_summary, "html.parser")
        img = soup.find("img")
        if img and img.get("src"):
            return urljoin(base_url, img["src"])
    return None


def load_sources(settings: Settings) -> SourceBundle:
    bundle = SourceBundle()
    path: Path = settings.sources_yaml
    if not path.exists():
        bundle.errors.append(f"sources.yaml not found: {path}")
        return bundle
    try:
        raw = yaml.safe_load(path.read_text(encoding="utf-8")) or {}
    except Exception as exc:  # noqa: BLE001 - report config errors to the health endpoint
        bundle.errors.append(f"sources.yaml parse error: {exc}")
        return bundle

    defaults = raw.get("defaults") or {}
    default_limit = int(defaults.get("per_source_limit", 8))
    for entry in raw.get("sources") or []:
        if not isinstance(entry, dict) or entry.get("enabled", True) is False:
            continue
        name = str(entry.get("name") or "").strip()
        category = str(entry.get("category") or "要闻").strip() or "要闻"
        rss = str(entry.get("rss") or "").strip()
        route = str(entry.get("route") or "").strip()
        if not rss and route:
            rss = settings.rsshub_base + (route if route.startswith("/") else "/" + route)
        if not name or not rss.startswith(("http://", "https://")):
            bundle.errors.append(f"invalid source entry: {name or entry!r}")
            continue
        bundle.sources.append(
            SourceSpec(
                name=name,
                category=category,
                weight=float(entry.get("weight", 1.0)),
                rss_url=rss,
                limit=max(1, int(entry.get("limit", default_limit))),
            )
        )
    quotas = raw.get("quotas") or {}
    for category, quota in quotas.items():
        if isinstance(quota, dict):
            bundle.quotas[str(category)] = {
                "min": int(quota.get("min", 0)),
                "max": int(quota.get("max", settings.max_items)),
            }
    if not bundle.sources:
        bundle.errors.append("no enabled sources configured")
    return bundle


async def _fetch_source(client: httpx.AsyncClient, source: SourceSpec, max_age_hours: float,
                        now_utc: datetime) -> list[FeedArticle]:
    response = await client.get(source.rss_url)
    if response.status_code != 200:
        raise RuntimeError(f"HTTP {response.status_code}")
    parsed = feedparser.parse(response.text)
    if getattr(parsed, "bozo", False) and not parsed.entries:
        raise RuntimeError("invalid feed")
    articles: list[FeedArticle] = []
    max_age = timedelta(hours=max_age_hours)
    for entry in parsed.entries[: source.limit]:
        title = _clean_title(entry.get("title", ""))
        link = (entry.get("link") or "").strip()
        if not title or not link.startswith(("http://", "https://")):
            continue
        published = _published(entry)
        if published is not None and now_utc - published > max_age:
            continue
        articles.append(
            FeedArticle(
                title=title,
                url=link,
                source=source.name,
                category=source.category,
                weight=source.weight,
                published_at=published,
                summary=_clean_text(entry.get("summary") or entry.get("description")),
                image_hint=_image_hint(entry, link),
            )
        )
    return articles


async def fetch_all(settings: Settings) -> tuple[list[FeedArticle], SourceBundle]:
    bundle = load_sources(settings)
    now_utc = datetime.now(timezone.utc)
    defaults = {}
    if settings.sources_yaml.exists():
        try:
            defaults = (yaml.safe_load(settings.sources_yaml.read_text(encoding="utf-8")) or {}).get("defaults") or {}
        except Exception:  # noqa: BLE001 - already reported by load_sources
            defaults = {}
    max_age_hours = float(defaults.get("max_age_hours", 24))
    timeout = float(defaults.get("fetch_timeout_s", settings.fetch_timeout_s))

    headers = {"User-Agent": settings.user_agent, "Accept": "application/rss+xml, application/xml, */*"}
    async with httpx.AsyncClient(timeout=timeout, follow_redirects=True, headers=headers) as client:
        tasks = [
            asyncio.create_task(_fetch_source(client, source, max_age_hours, now_utc))
            for source in bundle.sources
        ]
        results = await asyncio.gather(*tasks, return_exceptions=True)

    articles: list[FeedArticle] = []
    for source, result in zip(bundle.sources, results):
        if isinstance(result, BaseException):
            message = f"source={source.name} error={result}"
            log.warning(message)
            bundle.errors.append(message)
            continue
        log.info("source=%s articles=%d", source.name, len(result))
        articles.extend(result)
    return articles, bundle

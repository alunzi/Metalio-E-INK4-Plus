"""Article body extraction and candidate image discovery."""
from __future__ import annotations

import asyncio
import logging
import re
from dataclasses import dataclass, field
from urllib.parse import urljoin, urlparse

import httpx
import trafilatura
from bs4 import BeautifulSoup

from .config import Settings
from .fetcher import FeedArticle

log = logging.getLogger("news.extractor")
_BAD_IMAGE_RE = re.compile(r"(logo|icon|avatar|sprite|qrcode|qr_|advert|banner_|pixel)", re.I)
_IMAGE_EXT_RE = re.compile(r"\.(jpe?g|png|webp)(\?|#|$)", re.I)
_MAX_CANDIDATES = 5
_MAX_HTML_BYTES = 3 * 1024 * 1024


@dataclass
class CandidateImage:
    index: int
    url: str
    width: int = 0
    height: int = 0
    alt: str = ""


@dataclass
class ExtractedArticle:
    article: FeedArticle
    body: str = ""
    candidates: list[CandidateImage] = field(default_factory=list)


def _extract_body(html_text: str, url: str) -> str:
    try:
        text = trafilatura.extract(
            html_text,
            url=url,
            include_comments=False,
            include_tables=False,
            favor_precision=True,
        )
    except Exception as exc:  # noqa: BLE001 - fall back to a simple paragraph join
        log.debug("trafilatura failed url=%s error=%s", url, exc)
        text = None
    if text and text.strip():
        return text.strip()
    soup = BeautifulSoup(html_text, "html.parser")
    for tag in soup(["script", "style", "noscript", "nav", "header", "footer", "aside"]):
        tag.decompose()
    paragraphs = [p.get_text(" ", strip=True) for p in soup.find_all("p")]
    joined = "\n".join(p for p in paragraphs if len(p) >= 20)
    return joined.strip()


def _collect_candidates(html_text: str, base_url: str) -> list[CandidateImage]:
    soup = BeautifulSoup(html_text, "html.parser")
    urls: list[tuple[str, int, int, str]] = []

    for key in ("og:image", "twitter:image"):
        for meta in soup.find_all("meta"):
            if (meta.get("property") or meta.get("name") or "").lower() != key:
                continue
            content = (meta.get("content") or "").strip()
            if content.startswith(("http://", "https://", "//")):
                urls.append((urljoin(base_url, content), 0, 0, ""))

    for img in soup.find_all("img"):
        src = img.get("src") or img.get("data-src") or img.get("data-original") or ""
        src = src.strip()
        if not src or src.startswith("data:"):
            continue
        absolute = urljoin(base_url, src)
        if not absolute.startswith(("http://", "https://")):
            continue
        if not _IMAGE_EXT_RE.search(urlparse(absolute).path or ""):
            continue
        try:
            width = int(img.get("width") or 0)
            height = int(img.get("height") or 0)
        except (TypeError, ValueError):
            width = height = 0
        if width and height and (width < 300 or height < 200):
            continue
        urls.append((absolute, width, height, (img.get("alt") or "").strip()[:80]))

    result: list[CandidateImage] = []
    seen: set[str] = set()
    for url, width, height, alt in urls:
        key = url.split("#")[0]
        if key in seen or _BAD_IMAGE_RE.search(key):
            continue
        seen.add(key)
        result.append(CandidateImage(index=len(result), url=key, width=width, height=height, alt=alt))
        if len(result) >= _MAX_CANDIDATES:
            break
    return result


async def extract_article(client: httpx.AsyncClient, article: FeedArticle, settings: Settings) -> ExtractedArticle:
    try:
        response = await client.get(article.url)
        html_text = response.text if response.status_code == 200 else ""
        if len(html_text.encode("utf-8", errors="ignore")) > _MAX_HTML_BYTES:
            html_text = html_text[: _MAX_HTML_BYTES // 2]
    except Exception as exc:  # noqa: BLE001 - feed summary still keeps the item readable
        log.debug("fetch page failed url=%s error=%s", article.url, exc)
        html_text = ""

    body = ""
    candidates: list[CandidateImage] = []
    if html_text:
        body = await asyncio.to_thread(_extract_body, html_text, article.url)
        candidates = await asyncio.to_thread(_collect_candidates, html_text, article.url)
    if not body:
        body = article.summary
    if not candidates and article.image_hint:
        candidates = [CandidateImage(index=0, url=article.image_hint)]
    body = body[: settings.max_body_chars]
    return ExtractedArticle(article=article, body=body, candidates=candidates)

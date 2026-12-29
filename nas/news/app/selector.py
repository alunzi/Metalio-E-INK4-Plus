"""URL/title de-duplication and category-quota selection."""
from __future__ import annotations

import re
from datetime import datetime, timezone
from difflib import SequenceMatcher
from urllib.parse import parse_qsl, urlencode, urlparse, urlunparse

from .fetcher import FeedArticle

_TRACKING_PARAMS = {"spm", "from", "source", "share_token", "utm_source", "utm_medium",
                    "utm_campaign", "utm_term", "utm_content", "fbclid", "gclid"}
_NON_WORD_RE = re.compile(r"[^\w\u4e00-\u9fff]+", re.UNICODE)
_TITLE_SIMILARITY = 0.85


def normalize_url(url: str) -> str:
    parsed = urlparse(url.strip())
    query = [(k, v) for k, v in parse_qsl(parsed.query, keep_blank_values=False)
             if not k.lower().startswith("utm_") and k.lower() not in _TRACKING_PARAMS]
    return urlunparse((parsed.scheme.lower(), parsed.netloc.lower(), parsed.path.rstrip("/"),
                       "", urlencode(query), ""))


def title_signature(title: str) -> str:
    return _NON_WORD_RE.sub("", title).lower()


def _freshness(published: datetime | None, now_utc: datetime) -> float:
    if published is None:
        return 0.0
    age_hours = max(0.0, (now_utc - published.astimezone(timezone.utc)).total_seconds() / 3600.0)
    return max(0.0, 1.0 - age_hours / 24.0)


def dedupe_articles(articles: list[FeedArticle]) -> list[FeedArticle]:
    now_utc = datetime.now(timezone.utc)
    ranked = sorted(
        articles,
        key=lambda a: (round(a.weight + 0.5 * _freshness(a.published_at, now_utc), 4),
                       a.published_at or datetime.min.replace(tzinfo=timezone.utc)),
        reverse=True,
    )
    kept: list[FeedArticle] = []
    urls: set[str] = set()
    signatures: list[str] = []
    for article in ranked:
        url_key = normalize_url(article.url)
        signature = title_signature(article.title)
        if not signature or url_key in urls:
            continue
        if any(SequenceMatcher(None, signature, other).ratio() >= _TITLE_SIMILARITY for other in signatures):
            continue
        article.score = round(article.weight + 0.5 * _freshness(article.published_at, now_utc), 4)
        kept.append(article)
        urls.add(url_key)
        signatures.append(signature)
    return kept


def select_articles(articles: list[FeedArticle], quotas: dict[str, dict[str, int]],
                    max_items: int) -> list[FeedArticle]:
    deduped = dedupe_articles(articles)
    if not deduped:
        return []

    quota_order = list(quotas.keys())
    selected: list[FeedArticle] = []
    used: set[int] = set()

    for category in quota_order:
        category_max = int(quotas[category].get("max", max_items))
        pool = [a for a in deduped if a.category == category and id(a) not in used]
        for article in pool[:category_max]:
            selected.append(article)
            used.add(id(article))

    if len(selected) < max_items:
        for article in deduped:
            if len(selected) >= max_items:
                break
            if id(article) not in used:
                selected.append(article)
                used.add(id(article))

    selected = selected[:max_items]
    order = {category: idx for idx, category in enumerate(quota_order)}
    selected.sort(key=lambda a: (order.get(a.category, len(order)), -a.score))
    for idx, article in enumerate(selected):
        article.id = f"{idx + 1:02d}"
    return selected

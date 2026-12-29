"""Data contract models shared by the publisher and API."""
from __future__ import annotations

from typing import Literal

from pydantic import BaseModel, Field

BlockType = Literal["p", "h", "li", "image", "quote"]

# Byte limits from docs/20261229_01-今日头条功能与NAS服务规划.md §4.1
LIMIT_TITLE = 160
LIMIT_SOURCE = 60
LIMIT_CATEGORY = 30
LIMIT_URL = 512
LIMIT_DIGEST = 400
LIMIT_TEXT_P = 600
LIMIT_TEXT_H = 200
LIMIT_TEXT_QUOTE = 400
LIMIT_LIST_ITEM = 240
LIMIT_LIST_COUNT = 5
LIMIT_CAPTION = 160
MAX_ITEMS = 30
MAX_BLOCKS = 40
MAX_IMAGES_PER_ITEM = 3
MAX_FEED_BYTES = 256 * 1024


def truncate_utf8(text: str, max_bytes: int) -> str:
    """Cut text to at most max_bytes without splitting a UTF-8 character."""
    data = text.encode("utf-8")
    if len(data) <= max_bytes:
        return text
    return data[:max_bytes].decode("utf-8", errors="ignore")


def truncate_chars(text: str, max_chars: int) -> str:
    return text if len(text) <= max_chars else text[: max(0, max_chars - 1)] + "…"


class FeedImage(BaseModel):
    url: str
    w: int = 0
    h: int = 0


class FeedBlock(BaseModel):
    type: BlockType
    text: str | None = None
    items: list[str] | None = None
    url: str | None = None
    caption: str | None = None


class FeedItem(BaseModel):
    id: str
    title: str
    source: str
    category: str = "要闻"
    published_at: str | None = None
    url: str | None = None
    digest: str = ""
    cover: FeedImage | None = None
    blocks: list[FeedBlock] = Field(default_factory=list)


class NewsFeed(BaseModel):
    date: str
    updated_at: str
    items: list[FeedItem]

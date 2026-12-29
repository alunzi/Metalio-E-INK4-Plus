"""OpenAI-compatible chat formatting with validation and rule-based fallback."""
from __future__ import annotations

import asyncio
import json
import logging
import re

import httpx

from .config import Settings
from .extractor import CandidateImage
from .fetcher import FeedArticle
from .prompts import SYSTEM_PROMPT, build_user_prompt

log = logging.getLogger("news.ai")
_FENCE_RE = re.compile(r"```(?:json)?\s*(.*?)```", re.S | re.I)


def parse_ai_content(content: str, max_blocks: int) -> dict | None:
    """Parse model text into a normalized {title, digest, blocks} dict or None."""
    if not isinstance(content, str) or not content.strip():
        return None
    text = content.strip()
    fenced = _FENCE_RE.search(text)
    if fenced:
        text = fenced.group(1).strip()
    start = text.find("{")
    end = text.rfind("}")
    if start == -1 or end <= start:
        return None
    try:
        data = json.loads(text[start:end + 1])
    except ValueError:
        return None
    return normalize_ai_data(data, max_blocks)


def normalize_ai_data(data: object, max_blocks: int) -> dict | None:
    if not isinstance(data, dict):
        return None
    title = data.get("title")
    digest = data.get("digest")
    blocks_raw = data.get("blocks")
    if not isinstance(title, str) or not title.strip():
        return None
    if not isinstance(digest, str):
        digest = ""
    if not isinstance(blocks_raw, list):
        blocks_raw = []

    blocks: list[dict] = []
    for item in blocks_raw:
        if len(blocks) >= max_blocks:
            break
        if not isinstance(item, dict):
            continue
        btype = str(item.get("type") or "").strip().lower()
        if btype in ("p", "h", "quote"):
            text = item.get("text")
            if isinstance(text, str) and text.strip():
                blocks.append({"type": btype, "text": text.strip()})
        elif btype == "li":
            raw_items = item.get("items")
            if isinstance(raw_items, list):
                items = [str(x).strip() for x in raw_items if isinstance(x, (str, int, float)) and str(x).strip()]
                if items:
                    blocks.append({"type": "li", "items": items[:5]})
        elif btype == "image":
            try:
                index = int(item.get("index"))
            except (TypeError, ValueError):
                continue
            if index < 0:
                continue
            caption = item.get("caption")
            blocks.append({
                "type": "image",
                "index": index,
                "caption": caption.strip() if isinstance(caption, str) else "",
            })
    if not blocks:
        return None
    return {"title": title.strip(), "digest": digest.strip(), "blocks": blocks}


def _split_long(text: str, max_chars: int) -> list[str]:
    text = text.strip()
    if len(text) <= max_chars:
        return [text] if text else []
    chunks: list[str] = []
    remaining = text
    while remaining and len(chunks) < 8:
        if len(remaining) <= max_chars:
            chunks.append(remaining)
            break
        cut = -1
        for marker in ("。", "！", "？", "；", ";", ". "):
            pos = remaining.rfind(marker, 0, max_chars)
            if pos > cut:
                cut = pos + len(marker)
        if cut < max_chars // 3:
            cut = max_chars
        chunks.append(remaining[:cut].strip())
        remaining = remaining[cut:].strip()
    return [c for c in chunks if c]


def fallback_content(article: FeedArticle, body: str, has_image: bool) -> dict:
    title = article.title if len(article.title) <= 24 else article.title[:23] + "…"
    flat = re.sub(r"\s+", " ", body).strip()
    digest = flat[:60] if len(flat) <= 60 else flat[:59] + "…"
    paragraphs: list[str] = []
    for line in re.split(r"[\n\r]+", body):
        for piece in _split_long(line, 120):
            if len(piece) >= 6:
                paragraphs.append(piece)
        if len(paragraphs) >= 6:
            break
    blocks: list[dict] = []
    if paragraphs:
        blocks.append({"type": "p", "text": paragraphs[0]})
        if has_image:
            blocks.append({"type": "image", "index": 0, "caption": ""})
        for piece in paragraphs[1:6]:
            blocks.append({"type": "p", "text": piece})
    if not blocks:
        blocks.append({"type": "p", "text": flat[:200] or article.title})
    return {"title": title, "digest": digest, "blocks": blocks}


class AIFormatter:
    def __init__(self, settings: Settings, client: httpx.AsyncClient) -> None:
        self.settings = settings
        self.client = client

    async def format(self, article: FeedArticle, body: str,
                     candidates: list[CandidateImage]) -> tuple[dict, bool]:
        if not self.settings.ai_enabled:
            return fallback_content(article, body, bool(candidates)), False

        payload: dict = {
            "model": self.settings.ai_model,
            "messages": [
                {"role": "system", "content": SYSTEM_PROMPT},
                {"role": "user", "content": build_user_prompt(article, body, candidates)},
            ],
            "max_tokens": self.settings.ai_max_tokens,
        }
        if self.settings.ai_temperature is not None:
            payload["temperature"] = self.settings.ai_temperature
        if self.settings.ai_json_mode:
            payload["response_format"] = {"type": "json_object"}

        for attempt in range(2):
            try:
                response = await self._chat(payload)
                choices = response.get("choices") or []
                message = (choices[0].get("message") or {}) if choices else {}
                content = message.get("content")
                if isinstance(content, list):  # tolerate providers returning content parts
                    content = "".join(str(part.get("text", "")) for part in content if isinstance(part, dict))
                parsed = parse_ai_content(content or "", self.settings.max_blocks)
                if parsed is not None:
                    return parsed, True
                log.warning("ai_parse_failed url=%s attempt=%d", article.url, attempt + 1)
            except Exception as exc:  # noqa: BLE001 - any failure falls back to rule layout
                log.warning("ai_request_failed url=%s attempt=%d error=%s", article.url, attempt + 1, exc)
            if attempt == 0:
                await asyncio.sleep(0.5)
        return fallback_content(article, body, bool(candidates)), False

    async def _chat(self, payload: dict) -> dict:
        url = f"{self.settings.ai_base_url}/chat/completions"
        headers = {
            "Authorization": f"Bearer {self.settings.ai_api_key}",
            "Content-Type": "application/json",
        }
        last_error: Exception | None = None
        for attempt in range(3):
            try:
                response = await self.client.post(
                    url, json=payload, headers=headers, timeout=self.settings.ai_timeout_s
                )
            except httpx.HTTPError as exc:
                last_error = exc
            else:
                if response.status_code == 200:
                    return response.json()
                if response.status_code in (429, 500, 502, 503, 504):
                    last_error = RuntimeError(f"HTTP {response.status_code}")
                else:
                    raise RuntimeError(f"HTTP {response.status_code}: {response.text[:200]}")
            if attempt < 2:
                await asyncio.sleep(1.0 if attempt == 0 else 3.0)
        raise RuntimeError(str(last_error))

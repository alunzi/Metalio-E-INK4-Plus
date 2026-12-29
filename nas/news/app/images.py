"""Image download, resize and JPEG compression for e-ink display."""
from __future__ import annotations

import asyncio
import io
import logging
import os
from pathlib import Path

import httpx
from PIL import Image, ImageOps

from .config import Settings

log = logging.getLogger("news.images")
MAX_DOWNLOAD_BYTES = 5 * 1024 * 1024
MIN_WIDTH = 80
MIN_HEIGHT = 60
# Several CDNs (e.g. image.cns.com.cn / i2.chinanews.com.cn) return 403 to bot-like UAs,
# so image downloads always present a plain browser UA.
_IMAGE_UA = ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
             "(KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36")


def _process_image(data: bytes, dest: Path, target_width: int, max_kb: int,
                   crop_aspect: float | None = None) -> tuple[int, int] | None:
    try:
        with Image.open(io.BytesIO(data)) as source:
            image = ImageOps.exif_transpose(source)
            if image.mode != "RGB":
                image = image.convert("RGB")
            width, height = image.size
            if width < MIN_WIDTH or height < MIN_HEIGHT:
                return None
            if crop_aspect:
                want_h = round(width / crop_aspect)
                if height > want_h:
                    top = (height - want_h) // 2
                    image = image.crop((0, top, width, top + want_h))
                else:
                    want_w = round(height * crop_aspect)
                    if want_w < width:
                        left = (width - want_w) // 2
                        image = image.crop((left, 0, left + want_w, height))
                width, height = image.size
            if width > target_width:
                height = max(1, round(height * target_width / width))
                width = target_width
                image = image.resize((width, height), Image.LANCZOS)
            max_bytes = max_kb * 1024
            quality = 80
            while True:
                buffer = io.BytesIO()
                image.save(buffer, format="JPEG", quality=quality, optimize=True)
                payload = buffer.getvalue()
                if len(payload) <= max_bytes:
                    break
                if quality > 45:
                    quality -= 10
                    continue
                if width <= 240:
                    return None
                width = int(width * 0.9)
                height = max(1, int(height * 0.9))
                image = image.resize((width, height), Image.LANCZOS)
                quality = 75
            dest.parent.mkdir(parents=True, exist_ok=True)
            tmp = dest.with_suffix(dest.suffix + ".tmp")
            tmp.write_bytes(payload)
            os.replace(tmp, dest)
            return width, height
    except Exception as exc:  # noqa: BLE001 - bad image is skipped, article keeps text
        log.debug("image process failed dest=%s error=%s", dest, exc)
        return None


async def fetch_image_bytes(client: httpx.AsyncClient, url: str,
                            referer: str | None = None) -> bytes | None:
    headers = {"User-Agent": _IMAGE_UA}
    if referer:
        headers["Referer"] = referer
    try:
        async with client.stream("GET", url, headers=headers, timeout=10.0) as response:
            if response.status_code != 200:
                return None
            content_type = response.headers.get("content-type", "")
            if content_type and not content_type.startswith("image/"):
                return None
            chunks: list[bytes] = []
            total = 0
            async for chunk in response.aiter_bytes():
                total += len(chunk)
                if total > MAX_DOWNLOAD_BYTES:
                    return None
                chunks.append(chunk)
    except httpx.HTTPError as exc:
        log.debug("image download failed url=%s error=%s", url, exc)
        return None
    if not chunks:
        return None
    return b"".join(chunks)


def store_image_variant(data: bytes, dest: Path, target_width: int, max_kb: int,
                        crop_aspect: float | None = None) -> tuple[int, int] | None:
    return _process_image(data, dest, target_width, max_kb, crop_aspect)


async def fetch_and_store_image(client: httpx.AsyncClient, url: str, dest: Path,
                                settings: Settings, referer: str | None = None) -> tuple[int, int] | None:
    data = await fetch_image_bytes(client, url, referer)
    if data is None:
        return None
    return await asyncio.to_thread(_process_image, data, dest, settings.image_width, settings.image_max_kb)

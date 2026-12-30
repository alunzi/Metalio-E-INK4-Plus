"""Local timezone helpers (Docker has tzdata; bare Windows falls back to UTC+8)."""
from __future__ import annotations

from datetime import datetime, timedelta, timezone
from zoneinfo import ZoneInfo

from .config import get_settings


def tzinfo():
    name = get_settings().tz
    try:
        return ZoneInfo(name)
    except Exception:
        if name in ("Asia/Shanghai", "Asia/Chongqing", "PRC"):
            return timezone(timedelta(hours=8), name)
        return timezone.utc


def now_local() -> datetime:
    return datetime.now(tzinfo())


def now_iso() -> str:
    return now_local().isoformat(timespec="seconds")

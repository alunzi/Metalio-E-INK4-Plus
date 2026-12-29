"""Environment-driven settings for the news service."""
from __future__ import annotations

import os
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path


def _env(name: str, default: str = "") -> str:
    value = os.environ.get(name)
    if value is None:
        return default
    value = value.strip()
    if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
        value = value[1:-1]
    return value


def _env_int(name: str, default: int) -> int:
    try:
        return int(_env(name, str(default)))
    except ValueError:
        return default


def _env_float(name: str, default: float | None) -> float | None:
    raw = _env(name)
    if not raw:
        return default
    try:
        return float(raw)
    except ValueError:
        return default


def _env_optional_float(name: str, default: float | None) -> float | None:
    """Unset keeps default; explicitly empty string means None (omit field)."""
    if name not in os.environ:
        return default
    raw = _env(name)
    if not raw:
        return None
    try:
        return float(raw)
    except ValueError:
        return default


def _env_bool(name: str, default: bool) -> bool:
    raw = _env(name)
    if not raw:
        return default
    return raw.lower() in ("1", "true", "yes", "on")


@dataclass(frozen=True)
class Settings:
    tz: str = "Asia/Shanghai"
    cron: str = "30 6 * * *"
    max_items: int = 120
    ai_max_items: int = 40
    max_blocks: int = 24
    max_body_chars: int = 6000
    image_width: int = 640
    image_max_kb: int = 120
    thumb_width: int = 320
    thumb_max_kb: int = 30
    archive_days: int = 7
    public_base_url: str = "http://192.168.31.118:8080"
    rsshub_base: str = "http://rsshub:1200"
    admin_token: str = ""
    data_dir: Path = Path("/app/data")
    out_dir: Path = Path("/app/out")
    config_dir: Path = Path("/app/config")
    ai_base_url: str = ""
    ai_api_key: str = ""
    ai_model: str = ""
    ai_json_mode: bool = True
    ai_temperature: float | None = 0.3
    ai_max_tokens: int = 1200
    ai_timeout_s: float = 40.0
    ai_concurrency: int = 6
    fetch_timeout_s: float = 12.0
    extract_concurrency: int = 8
    image_concurrency: int = 4
    user_agent: str = "Mozilla/5.0 (compatible; MetalioNewsBot/1.0)"

    @property
    def today_json(self) -> Path:
        return self.out_dir / "today.json"

    @property
    def index_json(self) -> Path:
        return self.out_dir / "index.json"

    @property
    def archive_json(self) -> Path:
        return self.out_dir / "archive.json"

    @property
    def articles_dir(self) -> Path:
        return self.out_dir / "articles"

    @property
    def images_dir(self) -> Path:
        return self.out_dir / "images"

    @property
    def archive_dir(self) -> Path:
        return self.out_dir / "archive"

    @property
    def sources_yaml(self) -> Path:
        return self.config_dir / "sources.yaml"

    @property
    def db_path(self) -> Path:
        return self.data_dir / "news.db"

    @property
    def ai_enabled(self) -> bool:
        return bool(self.ai_base_url and self.ai_api_key and self.ai_model)

    @property
    def public_base(self) -> str:
        return self.public_base_url.rstrip("/")


@lru_cache(maxsize=1)
def get_settings() -> Settings:
    return Settings(
        tz=_env("NEWS_TZ", "Asia/Shanghai"),
        cron=_env("NEWS_CRON", "30 6 * * *"),
        max_items=min(300, max(3, _env_int("NEWS_MAX_ITEMS", 120))),
        ai_max_items=max(0, _env_int("NEWS_AI_MAX_ITEMS", 40)),
        max_blocks=max(1, _env_int("NEWS_MAX_BLOCKS", 24)),
        max_body_chars=max(500, _env_int("NEWS_MAX_BODY_CHARS", 6000)),
        image_width=max(160, _env_int("NEWS_IMAGE_WIDTH", 640)),
        image_max_kb=max(20, _env_int("NEWS_IMAGE_MAX_KB", 120)),
        thumb_width=min(640, max(120, _env_int("NEWS_THUMB_WIDTH", 320))),
        thumb_max_kb=max(10, _env_int("NEWS_THUMB_MAX_KB", 30)),
        archive_days=min(30, max(1, _env_int("NEWS_ARCHIVE_DAYS", _env_int("NEWS_RETENTION_DAYS", 7)))),
        public_base_url=_env("NEWS_PUBLIC_BASE_URL", "http://192.168.31.118:8080"),
        rsshub_base=_env("NEWS_RSSHUB_BASE", "http://rsshub:1200").rstrip("/"),
        admin_token=_env("ADMIN_TOKEN"),
        data_dir=Path(_env("NEWS_DATA_DIR", "/app/data")),
        out_dir=Path(_env("NEWS_OUT_DIR", "/app/out")),
        config_dir=Path(_env("NEWS_CONFIG_DIR", "/app/config")),
        ai_base_url=_env("AI_BASE_URL").rstrip("/"),
        ai_api_key=_env("AI_API_KEY"),
        ai_model=_env("AI_MODEL"),
        ai_json_mode=_env_bool("AI_JSON_MODE", True),
        ai_temperature=_env_optional_float("AI_TEMPERATURE", 0.3),
        ai_max_tokens=max(256, _env_int("AI_MAX_TOKENS", 1200)),
        ai_timeout_s=max(5.0, _env_float("AI_TIMEOUT_S", 40.0) or 40.0),
        ai_concurrency=max(1, _env_int("AI_CONCURRENCY", 6)),
        fetch_timeout_s=max(3.0, _env_float("NEWS_FETCH_TIMEOUT_S", 12.0) or 12.0),
        extract_concurrency=max(1, _env_int("NEWS_EXTRACT_CONCURRENCY", 8)),
        image_concurrency=max(1, _env_int("NEWS_IMAGE_CONCURRENCY", 4)),
        user_agent=_env("NEWS_USER_AGENT", "Mozilla/5.0 (compatible; MetalioNewsBot/1.0)"),
    )

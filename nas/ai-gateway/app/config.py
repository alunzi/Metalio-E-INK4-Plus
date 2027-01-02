"""Environment-driven settings for the Metalio AI gateway (N0-N2)."""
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


def _env_float(name: str, default: float) -> float:
    try:
        return float(_env(name, str(default)))
    except ValueError:
        return default


def _env_bool(name: str, default: bool) -> bool:
    raw = _env(name)
    if not raw:
        return default
    return raw.lower() in ("1", "true", "yes", "on")


def _env_set(name: str) -> frozenset[str]:
    raw = _env(name)
    return frozenset(part.strip() for part in raw.split(",") if part.strip())


@dataclass(frozen=True)
class Settings:
    tz: str = "Asia/Shanghai"
    public_base_url: str = "https://ai.example.com:8443"
    ws_public_url: str = ""
    ws_token: str = ""
    allowed_device_ids: frozenset[str] = frozenset()
    admin_token: str = ""

    data_dir: Path = Path("/app/data")
    archive_dir: Path = Path("/app/archive")
    max_upload_mb: int = 512
    max_recording_minutes: int = 240
    history_turns: int = 6
    # 今日头条 NAS 服务地址：语音助手 search_news / get_news_article 工具调用。
    news_api_base: str = "https://news.kiazoldyck.site:56667"

    # 微信读书（并入网关的 app/weread 模块；不单独起容器）
    weread_admin_token: str = ""
    weread_cache_max_mb: int = 512
    weread_cover_cache_max_mb: int = 50
    weread_embed_images: bool = True
    weread_max_images: int = 400
    weread_chapter_delay_ms: int = 200
    weread_shelf_ttl_s: int = 600

    # 公众号阅读（并入网关的 app/mp 模块；订阅 = 微读书架里的 MP_WXS_* 条目）
    mp_enabled: bool = True
    mp_sync_interval_min: int = 240
    mp_articles_per_account: int = 50
    mp_max_accounts: int = 50
    mp_request_delay_ms: int = 2000
    mp_prefetch_per_round: int = 6
    mp_prefetch_next: int = 2
    mp_wx_cookie: str = ""
    mp_wx_token: str = ""
    mp_cooldown_min: int = 240
    mp_content_cache_mb: int = 64
    mp_cover_cache_mb: int = 50
    mp_max_images_per_article: int = 40
    mp_image_max_kb: int = 160
    mp_image_width: int = 900

    llm_provider: str = "auto"
    llm_base_url: str = "https://api.deepseek.com/v1"
    llm_api_key: str = ""
    llm_model: str = "deepseek-chat"
    llm_temperature: float = 0.4
    llm_max_tokens: int = 800
    llm_timeout_s: float = 60.0

    asr_provider: str = "auto"
    asr_model: str = "small"
    asr_device: str = "cpu"
    asr_compute_type: str = "int8"
    asr_language: str = "zh"
    asr_beam_size: int = 3
    asr_initial_prompt: str = "以下是普通话语音转写，请输出简体中文。常见词：阅读器、墨水屏、待办、录音笔、电子书、会议纪要。"
    asr_base_url: str = ""
    asr_api_key: str = ""
    asr_api_model: str = "whisper-1"

    tts_provider: str = "auto"
    tts_voice: str = "zh-CN-XiaoxiaoNeural"
    tts_base_url: str = ""
    tts_api_key: str = ""
    tts_api_model: str = "tts-1"
    tts_voice_api: str = "alloy"
    tts_rate: str = "+0%"

    @property
    def files_dir(self) -> Path:
        return self.data_dir / "files"

    @property
    def docs_dir(self) -> Path:
        return self.data_dir / "documents"

    @property
    def uploads_dir(self) -> Path:
        return self.data_dir / "uploads"

    @property
    def ws_url(self) -> str:
        if self.ws_public_url:
            return self.ws_public_url
        base = self.public_base_url.rstrip("/")
        if base.startswith("https://"):
            base = "wss://" + base[len("https://"):]
        elif base.startswith("http://"):
            base = "ws://" + base[len("http://"):]
        return base + "/ws"

    def resolved_llm_provider(self) -> str:
        if self.llm_provider != "auto":
            return self.llm_provider
        return "openai" if self.llm_api_key else "mock"

    def resolved_asr_provider(self) -> str:
        if self.asr_provider != "auto":
            return self.asr_provider
        try:
            import faster_whisper  # noqa: F401
            return "faster_whisper"
        except Exception:
            if self.asr_base_url and self.asr_api_key:
                return "openai"
            return "mock"

    def resolved_tts_provider(self) -> str:
        if self.tts_provider != "auto":
            return self.tts_provider
        try:
            import edge_tts  # noqa: F401
            return "edge"
        except Exception:
            if self.tts_base_url and self.tts_api_key:
                return "openai"
            return "mock"


@lru_cache(maxsize=1)
def get_settings() -> Settings:
    data_dir = Path(_env("DATA_DIR", "/app/data"))
    return Settings(
        tz=_env("TZ", "Asia/Shanghai") or "Asia/Shanghai",
        public_base_url=_env("PUBLIC_BASE_URL", "https://ai.example.com:8443").rstrip("/"),
        ws_public_url=_env("WS_PUBLIC_URL"),
        ws_token=_env("WS_TOKEN"),
        allowed_device_ids=_env_set("ALLOWED_DEVICE_IDS"),
        admin_token=_env("ADMIN_TOKEN"),
        data_dir=data_dir,
        archive_dir=Path(_env("ARCHIVE_DIR", str(data_dir / "archive"))),
        max_upload_mb=_env_int("MAX_UPLOAD_MB", 512),
        max_recording_minutes=_env_int("MAX_RECORDING_MINUTES", 240),
        history_turns=_env_int("HISTORY_TURNS", 6),
        news_api_base=_env("NEWS_API_BASE", "https://news.kiazoldyck.site:56667").rstrip("/"),
        weread_admin_token=_env("WEREAD_ADMIN_TOKEN", _env("ADMIN_TOKEN")),
        weread_cache_max_mb=_env_int("WEREAD_CACHE_MAX_MB", 512),
        weread_cover_cache_max_mb=_env_int("WEREAD_COVER_CACHE_MAX_MB", 50),
        weread_embed_images=_env_bool("WEREAD_EMBED_IMAGES", True),
        weread_max_images=_env_int("WEREAD_MAX_IMAGES", 400),
        weread_chapter_delay_ms=_env_int("WEREAD_CHAPTER_DELAY_MS", 200),
        weread_shelf_ttl_s=_env_int("WEREAD_SHELF_TTL_S", 600),
        mp_enabled=_env_bool("MP_ENABLED", True),
        mp_sync_interval_min=max(15, _env_int("MP_SYNC_INTERVAL_MIN", 240)),
        mp_articles_per_account=max(10, min(200, _env_int("MP_ARTICLES_PER_ACCOUNT", 50))),
        mp_max_accounts=max(1, _env_int("MP_MAX_ACCOUNTS", 50)),
        mp_request_delay_ms=max(500, _env_int("MP_REQUEST_DELAY_MS", 2000)),
        mp_prefetch_per_round=max(0, _env_int("MP_PREFETCH_PER_ROUND", 6)),
        mp_prefetch_next=max(0, _env_int("MP_PREFETCH_NEXT", 2)),
        mp_wx_cookie=_env("MP_WX_COOKIE"),
        mp_wx_token=_env("MP_WX_TOKEN"),
        mp_cooldown_min=max(30, _env_int("MP_COOLDOWN_MIN", 240)),
        mp_content_cache_mb=max(0, _env_int("MP_CONTENT_CACHE_MB", 64)),
        mp_cover_cache_mb=max(0, _env_int("MP_COVER_CACHE_MB", 50)),
        mp_max_images_per_article=max(0, _env_int("MP_MAX_IMAGES_PER_ARTICLE", 40)),
        mp_image_max_kb=max(20, _env_int("MP_IMAGE_MAX_KB", 160)),
        mp_image_width=min(1600, max(320, _env_int("MP_IMAGE_WIDTH", 900))),
        llm_provider=_env("LLM_PROVIDER", "auto"),
        llm_base_url=_env("LLM_BASE_URL", "https://api.deepseek.com/v1").rstrip("/"),
        llm_api_key=_env("LLM_API_KEY"),
        llm_model=_env("LLM_MODEL", "deepseek-chat"),
        llm_temperature=_env_float("LLM_TEMPERATURE", 0.4),
        llm_max_tokens=_env_int("LLM_MAX_TOKENS", 800),
        llm_timeout_s=_env_float("LLM_TIMEOUT_S", 60.0),
        asr_provider=_env("ASR_PROVIDER", "auto"),
        asr_model=_env("ASR_MODEL", "small"),
        asr_device=_env("ASR_DEVICE", "cpu"),
        asr_compute_type=_env("ASR_COMPUTE_TYPE", "int8"),
        asr_language=_env("ASR_LANGUAGE", "zh"),
        asr_beam_size=max(1, _env_int("ASR_BEAM_SIZE", 3)),
        asr_initial_prompt=_env(
            "ASR_INITIAL_PROMPT", "以下是普通话语音转写，请输出简体中文。常见词：阅读器、墨水屏、待办、录音笔、电子书、会议纪要。"
        ),
        asr_base_url=_env("ASR_BASE_URL").rstrip("/"),
        asr_api_key=_env("ASR_API_KEY"),
        asr_api_model=_env("ASR_API_MODEL", "whisper-1"),
        tts_provider=_env("TTS_PROVIDER", "auto"),
        tts_voice=_env("TTS_VOICE", "zh-CN-XiaoxiaoNeural"),
        tts_base_url=_env("TTS_BASE_URL").rstrip("/"),
        tts_api_key=_env("TTS_API_KEY"),
        tts_api_model=_env("TTS_API_MODEL", "tts-1"),
        tts_voice_api=_env("TTS_VOICE_API", "alloy"),
        tts_rate=_env("TTS_RATE", "+0%"),
    )

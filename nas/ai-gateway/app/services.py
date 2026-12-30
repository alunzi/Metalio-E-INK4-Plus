"""Process-wide service singletons (gateway, ASR, TTS, LLM, tools, jobs)."""
from __future__ import annotations

from dataclasses import dataclass

from .asr import Asr
from .builtin_tools import get_registry
from .config import Settings, get_settings
from .dialog import DialogEngine
from .jobs import JobManager
from .llm import LLMClient
from .tool_registry import ToolRegistry
from .tts import Tts


@dataclass
class Services:
    settings: Settings
    asr: Asr
    tts: Tts
    llm: LLMClient
    registry: ToolRegistry
    jobs: JobManager
    dialog: DialogEngine
    init_error: str = ""


_services: Services | None = None


def init_services(settings: Settings | None = None) -> Services:
    global _services
    settings = settings or get_settings()
    registry = get_registry()
    asr = Asr(settings)
    tts = Tts(settings)
    llm = LLMClient(settings)
    jobs = JobManager()
    _services = Services(
        settings=settings,
        asr=asr,
        tts=tts,
        llm=llm,
        registry=registry,
        jobs=jobs,
        dialog=DialogEngine(settings, llm, tts, registry),
    )
    from .recordings import process_recording

    jobs.register("transcribe_recording", process_recording)
    return _services


def get_services() -> Services:
    if _services is None:
        return init_services()
    return _services

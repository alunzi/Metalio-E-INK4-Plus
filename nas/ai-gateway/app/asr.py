"""ASR providers (pluggable): mock / faster_whisper (local CPU) / openai-compatible."""
from __future__ import annotations

import asyncio
import io
import os
import threading
import wave

from .config import Settings


class AsrError(Exception):
    pass


class Asr:
    def __init__(self, settings: Settings):
        self.settings = settings
        self.provider = settings.resolved_asr_provider()
        self._model = None
        self._lock = threading.Lock()
        # faster-whisper 模型不可并发调用：实时转写与问答可能同时触发
        self._infer_lock = threading.Lock()

    async def warmup(self) -> None:
        if self.provider != "faster_whisper":
            return
        try:
            await asyncio.to_thread(self._load_model)
        except Exception:
            pass

    def _load_model(self):
        with self._lock:
            if self._model is None:
                from faster_whisper import WhisperModel  # type: ignore

                download_root = str(self.settings.data_dir / "models" / "whisper")
                os.makedirs(download_root, exist_ok=True)
                self._model = WhisperModel(
                    self.settings.asr_model,
                    device=self.settings.asr_device,
                    compute_type=self.settings.asr_compute_type,
                    download_root=download_root,
                )
            return self._model

    async def transcribe(self, pcm: bytes) -> str:
        if self.provider == "mock":
            return os.environ.get("MOCK_ASR_TEXT", "（演示识别结果）")
        if self.provider == "faster_whisper":
            return await asyncio.to_thread(self._transcribe_whisper, pcm)
        if self.provider == "openai":
            return await self._transcribe_openai(pcm)
        raise AsrError(f"unknown ASR provider: {self.provider}")

    def _transcribe_whisper(self, pcm: bytes) -> str:
        from .audio import normalize_for_asr, pcm16_to_float32

        model = self._load_model()
        audio = normalize_for_asr(pcm16_to_float32(pcm))
        language = self.settings.asr_language or None
        prompt = self.settings.asr_initial_prompt or None
        with self._infer_lock:
            segments, _info = model.transcribe(
                audio,
                language=language,
                beam_size=self.settings.asr_beam_size,
                # 远场录音音量偏低，降低 VAD 判静音的门槛并缩短静音切分，避免整句被吞
                vad_filter=True,
                vad_parameters={
                    "threshold": 0.35,
                    "min_silence_duration_ms": 500,
                    "speech_pad_ms": 300,
                },
                condition_on_previous_text=False,
                initial_prompt=prompt,
            )
            return "".join(seg.text for seg in segments).strip()

    async def _transcribe_openai(self, pcm: bytes) -> str:
        import httpx  # type: ignore

        base = (self.settings.asr_base_url or "").rstrip("/")
        if not base or not self.settings.asr_api_key:
            raise AsrError("ASR_BASE_URL / ASR_API_KEY not configured")
        # 16 kHz s16 mono = 32 KB/s -> 10 min = 19.2 MB, under the common 25 MB limit.
        chunk_bytes = 32 * 2 * 1024 * 10 * 60
        texts: list[str] = []
        async with httpx.AsyncClient(timeout=120) as client:
            for offset in range(0, max(len(pcm), 1), chunk_bytes):
                part = pcm[offset:offset + chunk_bytes]
                if not part:
                    break
                buf = io.BytesIO()
                with wave.open(buf, "wb") as wf:
                    wf.setnchannels(1)
                    wf.setsampwidth(2)
                    wf.setframerate(16000)
                    wf.writeframes(part)
                buf.seek(0)
                response = await client.post(
                    f"{base}/audio/transcriptions",
                    headers={"Authorization": f"Bearer {self.settings.asr_api_key}"},
                    files={"file": ("speech.wav", buf.getvalue(), "audio/wav")},
                    data={"model": self.settings.asr_api_model, "language": self.settings.asr_language},
                )
                if response.status_code != 200:
                    raise AsrError(f"ASR HTTP {response.status_code}")
                texts.append((response.json().get("text") or "").strip())
        return "".join(texts).strip()

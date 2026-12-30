"""TTS providers (pluggable): mock / edge-tts / openai-compatible.

All providers return 16 kHz mono s16le PCM ready for Opus frame encoding.
"""
from __future__ import annotations

import asyncio
import os
from collections import OrderedDict

from .audio import transcode_to_pcm16
from .config import Settings


class TtsError(Exception):
    pass


class Tts:
    def __init__(self, settings: Settings):
        self.settings = settings
        self.provider = settings.resolved_tts_provider()
        self._cache: OrderedDict[str, bytes] = OrderedDict()
        self._cache_limit = 96

    def _cache_get(self, key: str) -> bytes | None:
        if key in self._cache:
            self._cache.move_to_end(key)
            return self._cache[key]
        return None

    def _cache_put(self, key: str, value: bytes) -> None:
        self._cache[key] = value
        while len(self._cache) > self._cache_limit:
            self._cache.popitem(last=False)

    async def synthesize(self, text: str) -> bytes:
        text = (text or "").strip()
        if not text:
            return b""
        key = f"{self.provider}|{text}"
        cached = self._cache_get(key)
        if cached is not None:
            return cached
        try:
            if self.provider == "mock":
                pcm = await self._synth_mock(text)
            elif self.provider == "edge":
                pcm = await self._synth_edge(text)
            elif self.provider == "openai":
                pcm = await self._synth_openai(text)
            else:
                raise TtsError(f"unknown TTS provider: {self.provider}")
        except Exception:
            pcm = b""
        if pcm:
            self._cache_put(key, pcm)
        return pcm

    async def _synth_mock(self, text: str) -> bytes:
        # Optional fixed tone/silence for local smoke tests; default no audio.
        return b""

    async def _synth_edge(self, text: str) -> bytes:
        import edge_tts  # type: ignore

        comm = edge_tts.Communicate(text, self.settings.tts_voice, rate=self.settings.tts_rate)
        buf = bytearray()
        async for chunk in comm.stream():
            if chunk.get("type") == "audio" and chunk.get("data"):
                buf.extend(chunk["data"])
        if not buf:
            return b""
        return await asyncio.to_thread(transcode_to_pcm16, bytes(buf))

    async def _synth_openai(self, text: str) -> bytes:
        import httpx  # type: ignore

        base = (self.settings.tts_base_url or "").rstrip("/")
        if not base or not self.settings.tts_api_key:
            raise TtsError("TTS_BASE_URL / TTS_API_KEY not configured")
        async with httpx.AsyncClient(timeout=60) as client:
            response = await client.post(
                f"{base}/audio/speech",
                headers={"Authorization": f"Bearer {self.settings.tts_api_key}"},
                json={
                    "model": self.settings.tts_api_model,
                    "voice": self.settings.tts_voice_api,
                    "input": text,
                    "response_format": "mp3",
                },
            )
            if response.status_code != 200:
                raise TtsError(f"TTS HTTP {response.status_code}")
            return await asyncio.to_thread(transcode_to_pcm16, response.content)

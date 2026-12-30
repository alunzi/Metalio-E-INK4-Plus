"""WebSocket voice channel (/ws): xiaozhi-compatible protocol, version 1 (raw Opus frames).

Flow: hello -> listen start -> binary Opus frames -> listen stop -> stt A2UI ->
tts start -> sentence_start(A2UI) + audio frames -> tts stop. `abort` cancels the
current answer. Device messages are matched case-sensitively as the firmware sends them.
"""
from __future__ import annotations

import asyncio
import contextlib
import json
import logging
import uuid

from fastapi import APIRouter, WebSocket, WebSocketDisconnect

from . import audio, devices
from .a2ui import a2ui_assistant_bubble, a2ui_user_bubble
from .services import get_services

logger = logging.getLogger("ai-gateway.ws")
router = APIRouter()

MIN_AUDIO_MS = 300


class WebSocketSink:
    """Per-turn sink: streams speech audio per sentence but shows ONE bubble per turn.

    Sentences are synthesized and sent as audio as they complete (low latency),
    while their text is accumulated; the whole assistant reply is pushed as a
    single A2UI Bubble right before ``tts stop`` (the firmware replaces the
    previous one-sentence-per-paragraph layout). Tool result cards follow the
    bubble as independent ResultCard messages.
    """

    def __init__(self, session: "VoiceSession"):
        self.session = session
        self._parts: list[str] = []
        self._cards: list[str] = []

    async def user_text(self, text: str) -> None:
        await self.session.send_json({"type": "stt", "text": a2ui_user_bubble(text)})

    async def start_speaking(self) -> None:
        self._parts = []
        self._cards = []
        await self.session.send_json({"type": "tts", "state": "start"})

    async def sentence(self, text: str, pcm: bytes) -> None:
        if text:
            self._parts.append(text)
        # 逐句状态帧不带 text：固件仅用于语音节奏，不逐句上屏
        await self.session.send_json({"type": "tts", "state": "sentence_start"})
        if not pcm:
            return
        try:
            packets = await asyncio.to_thread(audio.encode_opus_frames, pcm)
        except Exception:
            logger.exception("opus encode failed")
            return
        for packet in packets:
            await self.session.send_bytes(packet)

    async def tool_card(self, payload: str) -> None:
        if payload:
            self._cards.append(payload)

    async def stop_speaking(self) -> None:
        full = "".join(self._parts).strip()
        if full:
            await self.session.send_json(
                {"type": "tts", "state": "sentence_start", "text": a2ui_assistant_bubble(full)}
            )
        for card in self._cards:
            await self.session.send_json({"type": "tts", "state": "sentence_start", "text": card})
        self._parts = []
        self._cards = []
        await self.session.send_json({"type": "tts", "state": "stop"})


class VoiceSession:
    def __init__(self, ws: WebSocket, device_id: str):
        self.ws = ws
        self.device_id = device_id or "unknown"
        self.services = get_services()
        self.settings = self.services.settings
        self.send_lock = asyncio.Lock()
        self.listening = False
        self.decoder: audio.OpusStreamDecoder | None = None
        self.turn_task: asyncio.Task | None = None
        self.max_pcm_bytes = 32 * 2 * self.settings.max_recording_minutes * 60

    async def send_json(self, payload: dict) -> None:
        text = json.dumps(payload, ensure_ascii=False, separators=(",", ":"))
        async with self.send_lock:
            await self.ws.send_text(text)

    async def send_bytes(self, payload: bytes) -> None:
        async with self.send_lock:
            await self.ws.send_bytes(payload)

    async def run(self) -> None:
        try:
            hello = await self._wait_hello()
            if hello is None:
                return
            devices.ensure_device(
                self.device_id,
                {"client_id": str(hello.get("client_id", "")), "protocol_version": hello.get("version", 1)},
            )
            await self.send_json(
                {
                    "type": "hello",
                    "transport": "websocket",
                    "session_id": uuid.uuid4().hex[:16],
                    "audio_params": {"format": "opus", "sample_rate": 16000, "channels": 1, "frame_duration": 60},
                }
            )
            while True:
                try:
                    message = await asyncio.wait_for(self.ws.receive(), timeout=180)
                except asyncio.TimeoutError:
                    break
                if message["type"] == "websocket.disconnect":
                    break
                if message.get("bytes") is not None:
                    await self._on_binary(message["bytes"])
                elif message.get("text") is not None:
                    await self._on_text(message["text"])
        except WebSocketDisconnect:
            pass
        except Exception:  # noqa: BLE001 - session errors must not crash the worker
            logger.exception("voice session error device=%s", self.device_id)
        finally:
            self.listening = False
            await self._cancel_turn()

    async def _wait_hello(self) -> dict | None:
        try:
            deadline = asyncio.get_running_loop().time() + 10.0
            while True:
                remaining = deadline - asyncio.get_running_loop().time()
                if remaining <= 0:
                    await self.ws.close(code=4408)
                    return None
                message = await asyncio.wait_for(self.ws.receive(), timeout=remaining)
                if message["type"] == "websocket.disconnect":
                    return None
                text = message.get("text")
                if not text:
                    continue
                try:
                    data = json.loads(text)
                except ValueError:
                    continue
                if isinstance(data, dict) and data.get("type") == "hello":
                    return data
        except asyncio.TimeoutError:
            with contextlib.suppress(Exception):
                await self.ws.close(code=4408)
            return None

    async def _on_binary(self, payload: bytes) -> None:
        if not self.listening or not payload:
            return
        if self.decoder is None:
            self.decoder = audio.OpusStreamDecoder(16000)
        if len(self.decoder.pcm) >= self.max_pcm_bytes:
            return
        try:
            await asyncio.to_thread(self.decoder.feed, payload)
        except Exception:
            pass

    async def _on_text(self, text: str) -> None:
        try:
            data = json.loads(text)
        except ValueError:
            return
        if not isinstance(data, dict):
            return
        kind = data.get("type")
        if kind == "listen":
            state = data.get("state")
            if state == "start":
                await self._cancel_turn()
                await asyncio.to_thread(self._reset_capture)
                self.listening = True
            elif state == "stop":
                if self.listening:
                    self.listening = False
                    pcm = await asyncio.to_thread(self._take_capture)
                    await self._start_turn(pcm)
            elif state in ("detect",):
                sink = WebSocketSink(self)
                await self._speak_text(sink, "图片提问暂时还没有开放。")
            return
        if kind == "abort":
            await self._cancel_turn()
            return
        if kind == "mcp":
            logger.debug("device mcp message device=%s", self.device_id)
            return
        if kind == "action":
            logger.info("device action device=%s payload=%s", self.device_id, json.dumps(data.get("payload", {}))[:200])
            return

    def _reset_capture(self) -> None:
        self.decoder = audio.OpusStreamDecoder(16000)

    def _take_capture(self) -> bytes:
        if self.decoder is None:
            return b""
        try:
            return self.decoder.take()
        except Exception:
            return bytes(self.decoder.pcm)
        finally:
            self.decoder = None

    async def _start_turn(self, pcm: bytes) -> None:
        await self._cancel_turn()
        self.turn_task = asyncio.create_task(self._run_turn(pcm), name="voice-turn")

    async def _cancel_turn(self) -> None:
        task = self.turn_task
        self.turn_task = None
        if task is not None and not task.done():
            task.cancel()
            with contextlib.suppress(asyncio.CancelledError, Exception):
                await task

    async def _speak_text(self, sink: WebSocketSink, text: str) -> None:
        try:
            await sink.start_speaking()
            await sink.sentence(text, b"")
            await sink.stop_speaking()
        except Exception:
            pass

    async def _run_turn(self, pcm: bytes) -> None:
        sink = WebSocketSink(self)
        if audio.pcm_duration_ms(pcm) < MIN_AUDIO_MS:
            await self._speak_text(sink, "没听清，请再说一次。")
            return
        try:
            text = (await self.services.asr.transcribe(pcm)).strip()
        except asyncio.CancelledError:
            raise
        except Exception:
            logger.exception("asr failed device=%s", self.device_id)
            await self._speak_text(sink, "语音识别暂时不可用，请稍后再试。")
            return
        if not text:
            await self._speak_text(sink, "没听清，请再说一次。")
            return
        logger.info("turn device=%s chars=%d", self.device_id, len(text))
        await self.services.dialog.handle_turn(self.device_id, text, sink)


@router.websocket("/ws")
async def ws_endpoint(ws: WebSocket):
    settings = get_services().settings
    headers = ws.headers
    token = (headers.get("authorization") or "").strip()
    device_id = (headers.get("device-id") or "").strip() or "unknown"
    if settings.ws_token:
        accept_raw = settings.ws_token
        accept_bearer = f"Bearer {settings.ws_token}"
        if token not in (accept_raw, accept_bearer):
            await ws.close(code=4401)
            return
    if settings.allowed_device_ids and device_id not in settings.allowed_device_ids:
        await ws.close(code=4403)
        return
    await ws.accept()
    session = VoiceSession(ws, device_id)
    await session.run()

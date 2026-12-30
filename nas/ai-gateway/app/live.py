"""Live upload sessions: incremental transcription while a recording is still being uploaded.

The device streams raw 16 kHz mono s16le PCM during recording
(``/api/files/upload/init`` with ``stream="pcm16"``, then PUT appends).
This module keeps one in-memory session per upload, slices the growing PCM
into quiet-boundary windows (~20-30 s) and transcribes each window in the
background so that by the time recording stops almost all audio is already
transcribed.  The final job only has to transcribe the remaining tail.
"""
from __future__ import annotations

import asyncio
import logging
import time
from dataclasses import dataclass, field
from pathlib import Path

logger = logging.getLogger(__name__)

BYTES_PER_SEC = 32000  # 16 kHz * s16 mono
FRAME_BYTES = 640  # 20 ms
WINDOW_FIRST_BYTES = 18 * BYTES_PER_SEC  # 第一段尽快出字
WINDOW_MIN_BYTES = 26 * BYTES_PER_SEC  # 后续窗口至少积累 26s，窗口接近 30s
WINDOW_TARGET_BYTES = 30 * BYTES_PER_SEC
WINDOW_SCAN_BYTES = 5 * BYTES_PER_SEC


def join_text(first: str, second: str) -> str:
    """Join incremental ASR segments without adding spaces between CJK text."""
    a = (first or "").strip()
    b = (second or "").strip()
    if not a:
        return b
    if not b:
        return a
    if a[-1].isascii() and a[-1].isalnum() and b[0].isascii() and b[0].isalnum():
        return a + " " + b
    return a + b


def _read_range(path: Path, start: int, end: int) -> bytes:
    with path.open("rb") as fh:
        fh.seek(start)
        return fh.read(max(0, end - start))


def _choose_window_end(path: Path, start: int, available: int) -> int:
    """Pick a window end (<= start+30 s) at the quietest 20 ms frame of the last 5 s."""
    target = min(available, start + WINDOW_TARGET_BYTES)
    earliest = start + WINDOW_FIRST_BYTES
    if target <= earliest + FRAME_BYTES * 2:
        return min(available, max(target, start + 3200)) & ~1
    lo = max(earliest, target - WINDOW_SCAN_BYTES)
    region = _read_range(path, lo, target)
    if len(region) < FRAME_BYTES * 4:
        return target & ~1
    try:
        import numpy as np  # type: ignore

        samples = np.frombuffer(region[: len(region) // 2 * 2], dtype=np.int16).astype("float32")
        usable = len(samples) // (FRAME_BYTES // 2) * (FRAME_BYTES // 2)
        if usable < FRAME_BYTES // 2 * 4:
            return target & ~1
        frames = samples[:usable].reshape(-1, FRAME_BYTES // 2)
        energy = np.sqrt((frames * frames).mean(axis=1))
        best = int(energy.argmin())
        end = lo + (best + 1) * FRAME_BYTES
        return max(earliest, min(target, end)) & ~1
    except Exception:
        return target & ~1


@dataclass
class LiveSession:
    upload_id: str
    part: Path
    text: str = ""
    processed: int = 0
    busy: bool = False
    closed: bool = False
    error: str = ""
    task: asyncio.Task | None = None
    updated_at: float = field(default_factory=time.time)


class LiveManager:
    """Process-wide (single event loop) registry of live PCM upload sessions."""

    def __init__(self) -> None:
        self._sessions: dict[str, LiveSession] = {}
        self._asr_gate: asyncio.Lock | None = None

    def _gate(self) -> asyncio.Lock:
        if self._asr_gate is None:
            self._asr_gate = asyncio.Lock()
        return self._asr_gate

    def ensure(self, upload_id: str, part: Path) -> LiveSession:
        session = self._sessions.get(upload_id)
        if session is None:
            session = LiveSession(upload_id=upload_id, part=part)
            self._sessions[upload_id] = session
        return session

    def get(self, upload_id: str) -> LiveSession | None:
        return self._sessions.get(upload_id)

    def drop(self, upload_id: str) -> None:
        session = self._sessions.pop(upload_id, None)
        if session is not None:
            session.closed = True

    def status(self, upload_id: str) -> dict:
        session = self._sessions.get(upload_id)
        if session is None:
            return {"chars": 0, "processed_ms": 0, "tail": "", "busy": False, "error": ""}
        text = session.text
        return {
            "chars": len(text),
            "processed_ms": session.processed // 32,
            "tail": text[-80:],
            "busy": session.busy,
            "error": session.error,
        }

    def snapshot(self, upload_id: str) -> dict:
        """Freeze the session for the final job; returns committed text + covered PCM bytes."""
        session = self._sessions.pop(upload_id, None)
        if session is None:
            return {"text": "", "pcm_bytes": 0, "chars": 0}
        session.closed = True
        return {"text": session.text, "pcm_bytes": session.processed, "chars": len(session.text)}

    def notify(self, upload_id: str) -> None:
        session = self._sessions.get(upload_id)
        if session is None or session.closed or session.busy:
            return
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:
            return
        session.busy = True
        session.task = loop.create_task(self._pump(session), name=f"live-asr-{upload_id}")

    async def _pump(self, session: LiveSession) -> None:
        upload_id = session.upload_id
        try:
            from .services import get_services

            asr = get_services().asr
            while True:
                if session.closed or self._sessions.get(upload_id) is not session:
                    break
                try:
                    available = session.part.stat().st_size
                except OSError:
                    break
                first = session.processed == 0
                threshold = WINDOW_FIRST_BYTES if first else WINDOW_MIN_BYTES
                if available - session.processed < threshold:
                    break
                end = await asyncio.to_thread(_choose_window_end, session.part, session.processed, available)
                if end <= session.processed:
                    break
                start = session.processed
                pcm = await asyncio.to_thread(_read_range, session.part, start, end)
                if len(pcm) < 3200:
                    break
                try:
                    async with self._gate():
                        text = (await asr.transcribe(pcm)).strip()
                except Exception:
                    logger.exception("live transcribe failed upload=%s", upload_id)
                    session.error = "asr_failed"
                    break
                if session.closed or self._sessions.get(upload_id) is not session:
                    break
                if text:
                    session.text = join_text(session.text, text)
                session.processed = end
                session.updated_at = time.time()
                logger.info(
                    "live window upload=%s covered=%.1fs chars=%d",
                    upload_id,
                    session.processed / BYTES_PER_SEC,
                    len(session.text),
                )
        except asyncio.CancelledError:
            raise
        except Exception:
            logger.exception("live pump crashed upload=%s", upload_id)
            session.error = "pump_failed"
        finally:
            session.busy = False
            session.task = None


manager = LiveManager()

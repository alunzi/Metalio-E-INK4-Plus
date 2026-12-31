"""Audio helpers: Opus (16 kHz mono, 60 ms frames) codec, WAV I/O, PCM transcode.

Uses PyAV (bundled FFmpeg with libopus) so the container needs no system ffmpeg.
Imports are lazy: text-only tests and mock mode work without PyAV.
"""
from __future__ import annotations

import io
import wave

SAMPLE_RATE = 16000
CHANNELS = 1
FRAME_MS = 60
FRAME_SAMPLES = SAMPLE_RATE * FRAME_MS // 1000  # 960
FRAME_BYTES = FRAME_SAMPLES * 2  # s16 mono


class AudioError(Exception):
    pass


def pcm_duration_ms(pcm: bytes, rate: int = SAMPLE_RATE) -> int:
    return int(len(pcm) / 2 / rate * 1000)


def decode_opus_packet(packets: list[bytes], rate: int = SAMPLE_RATE) -> bytes:
    """Decode a batch of raw Opus packets to s16le mono PCM."""
    if not packets:
        return b""
    import av  # type: ignore

    ctx = av.CodecContext.create("libopus", "r")
    ctx.sample_rate = 48000
    ctx.channels = 1
    ctx.layout = "mono"
    ctx.format = "s16"  # decoded frames are converted by the resampler below
    try:
        ctx.open()
    except Exception:
        # Older/newer PyAV may reject setting format on decode context.
        ctx = av.CodecContext.create("libopus", "r")
        ctx.sample_rate = 48000
        ctx.layout = "mono"
        ctx.open()
    resampler = av.AudioResampler(format="s16", layout="mono", rate=rate)
    out = bytearray()
    for raw in packets:
        for frame in ctx.decode(av.Packet(raw)):
            for resampled in resampler.resample(frame):
                out.extend(resampled.to_ndarray().tobytes())
    try:
        for resampled in resampler.resample(None):
            out.extend(resampled.to_ndarray().tobytes())
    except Exception:
        pass
    return bytes(out)


class OpusStreamDecoder:
    """Stateful decoder for one listening turn (one packet per binary WS frame)."""

    def __init__(self, rate: int = SAMPLE_RATE):
        self.rate = rate
        self.pcm = bytearray()
        self._ctx = None
        self._resampler = None
        self.packets = 0

    def _ensure(self):
        if self._ctx is not None:
            return
        import av  # type: ignore

        try:
            ctx = av.CodecContext.create("libopus", "r")
            ctx.sample_rate = 48000
            ctx.layout = "mono"
            ctx.open()
        except Exception:
            ctx = av.CodecContext.create("libopus", "r")
            ctx.sample_rate = 48000
            ctx.channels = 1
            ctx.open()
        self._ctx = ctx
        self._resampler = av.AudioResampler(format="s16", layout="mono", rate=self.rate)

    def feed(self, packet: bytes) -> int:
        """Decode one packet, append PCM to buffer, return appended bytes."""
        self._ensure()
        import av  # type: ignore

        before = len(self.pcm)
        try:
            for frame in self._ctx.decode(av.Packet(packet)):
                for resampled in self._resampler.resample(frame):
                    self.pcm.extend(resampled.to_ndarray().tobytes())
        except Exception as exc:  # corrupted frame: keep what we have
            raise AudioError(str(exc)) from exc
        self.packets += 1
        return len(self.pcm) - before

    def take(self) -> bytes:
        self.flush()
        data = bytes(self.pcm)
        self.pcm.clear()
        return data

    def flush(self) -> None:
        if self._resampler is None:
            return
        try:
            for resampled in self._resampler.resample(None):
                self.pcm.extend(resampled.to_ndarray().tobytes())
        except Exception:
            pass


def encode_opus_frames(pcm: bytes, rate: int = SAMPLE_RATE, frame_ms: int = FRAME_MS, bit_rate: int = 16000) -> list[bytes]:
    """Encode s16le mono PCM to raw Opus packets of fixed frame_ms (last frame zero-padded)."""
    import av  # type: ignore
    import numpy as np  # type: ignore

    frame_samples = rate * frame_ms // 1000
    frame_bytes = frame_samples * 2
    if not pcm:
        return []
    tail = len(pcm) % frame_bytes
    if tail:
        pcm += b"\x00" * (frame_bytes - tail)

    ctx = av.CodecContext.create("libopus", "w")
    ctx.sample_rate = rate
    ctx.layout = "mono"
    ctx.format = "s16"
    ctx.bit_rate = bit_rate
    ctx.options = {"frame_duration": str(int(frame_ms))}
    ctx.open()
    packets: list[bytes] = []
    pts = 0
    for offset in range(0, len(pcm), frame_bytes):
        chunk = pcm[offset:offset + frame_bytes]
        samples = np.frombuffer(chunk, dtype=np.int16).reshape(1, -1)
        frame = av.AudioFrame.from_ndarray(samples, format="s16", layout="mono")
        frame.sample_rate = rate
        frame.pts = pts
        pts += frame_samples
        for packet in ctx.encode(frame):
            packets.append(bytes(packet))
    return packets


def transcode_to_pcm16(data: bytes, rate: int = SAMPLE_RATE) -> bytes:
    """Decode arbitrary audio (mp3/ogg/wav...) to s16le mono PCM at `rate`."""
    if not data:
        return b""
    import av  # type: ignore

    out = bytearray()
    with av.open(io.BytesIO(data)) as container:
        stream = next((s for s in container.streams if s.type == "audio"), None)
        if stream is None:
            raise AudioError("no audio stream")
        resampler = av.AudioResampler(format="s16", layout="mono", rate=rate)
        for frame in container.decode(stream):
            for resampled in resampler.resample(frame):
                out.extend(resampled.to_ndarray().tobytes())
        try:
            for resampled in resampler.resample(None):
                out.extend(resampled.to_ndarray().tobytes())
        except Exception:
            pass
    return bytes(out)


def wav_header_bytes(data_bytes: int, rate: int = SAMPLE_RATE) -> bytes:
    """Build a canonical 44-byte PCM WAV header for mono s16le data."""
    import struct

    byte_rate = rate * CHANNELS * 2
    return struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + data_bytes,
        b"WAVE",
        b"fmt ",
        16,
        1,
        CHANNELS,
        rate,
        byte_rate,
        CHANNELS * 2,
        16,
        b"data",
        data_bytes,
    )


def write_wav(path, pcm: bytes, rate: int = SAMPLE_RATE) -> None:
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        wf.writeframes(pcm)


def read_wav_pcm16(path, rate: int = SAMPLE_RATE) -> bytes:
    """Read a 16 kHz mono 16-bit WAV; other rates are resampled via PyAV."""
    with wave.open(str(path), "rb") as wf:
        channels, width, src_rate = wf.getnchannels(), wf.getsampwidth(), wf.getframerate()
        frames = wf.readframes(wf.getnframes())
    if channels == 1 and width == 2 and src_rate == rate:
        return frames
    raise AudioError(f"unsupported wav format: {src_rate}Hz {channels}ch {width * 8}bit")


def pcm16_to_float32(pcm: bytes):
    import numpy as np  # type: ignore

    return np.frombuffer(pcm, dtype=np.int16).astype("float32") / 32768.0


def normalize_for_asr(audio, target_peak: float = 0.9, max_gain: float = 16.0):
    """Peak-normalize a float32 waveform before ASR.

    The built-in microphone records far-field speech at a low level; Whisper's
    log-mel front end loses detail on quiet input.  Scale the peak up toward
    -1 dBFS (or down if it clips), capped at max_gain so near-silence/noise
    isn't blown up into loud hiss.
    """
    import numpy as np  # type: ignore

    if audio is None or len(audio) == 0:
        return audio
    peak = float(np.max(np.abs(audio)))
    if peak < 1e-4:
        return audio
    gain = target_peak / peak
    if gain > max_gain:
        gain = max_gain
    if 0.97 <= gain <= 1.03:
        return audio
    return (audio * gain).astype("float32")

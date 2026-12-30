"""End-to-end smoke test against a running gateway (mock providers are fine).

Usage (from nas/ai-gateway):
    python scripts/smoke_test.py --base http://127.0.0.1:8000 --token <WS_TOKEN>
"""
from __future__ import annotations

import argparse
import asyncio
import hashlib
import io
import json
import math
import struct
import sys
import time
import wave
from pathlib import Path

import httpx
import websockets

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

DEVICE_ID = "aa:bb:cc:dd:ee:ff"


def a2ui_text_of(message: dict) -> str:
    payload = message.get("text", "")
    try:
        doc = json.loads(payload)
        comps = doc["updateComponents"]["components"]
        return " ".join(c.get("text", "") for c in comps if c.get("component") == "Text")
    except Exception:
        return payload


def make_sine_pcm(seconds: float = 1.2) -> bytes:
    samples = int(16000 * seconds)
    data = bytearray()
    for i in range(samples):
        value = int(6000 * math.sin(2 * math.pi * 440 * i / 16000))
        data += struct.pack("<h", value)
    return bytes(data)


def make_opus_packets(pcm: bytes) -> list[bytes]:
    try:
        from app.audio import encode_opus_frames
        return encode_opus_frames(pcm)
    except Exception as exc:  # PyAV not installed on the test host
        print(f"[warn] opus encode unavailable: {exc}")
        return []


async def ws_turn(ws, packets: list[bytes]):
    await ws.send(json.dumps({"type": "listen", "state": "start", "mode": "manual"}))
    for packet in packets:
        await ws.send(packet)
    await ws.send(json.dumps({"type": "listen", "state": "stop"}))
    messages = []
    while True:
        raw = await asyncio.wait_for(ws.recv(), 15)
        if isinstance(raw, bytes):
            messages.append(("binary", len(raw)))
            continue
        data = json.loads(raw)
        messages.append(data)
        if data.get("type") == "tts" and data.get("state") == "stop":
            break
    return messages


async def ws_flow(base_ws: str, token: str, headers: dict):
    async with websockets.connect(base_ws, additional_headers=headers) as ws:
        await ws.send(json.dumps({
            "type": "hello", "version": 1, "transport": "websocket",
            "features": {"mcp": True},
            "audio_params": {"format": "opus", "sample_rate": 16000, "channels": 1, "frame_duration": 60},
        }))
        hello = json.loads(await asyncio.wait_for(ws.recv(), 5))
        assert hello["type"] == "hello" and hello["transport"] == "websocket", hello
        print("hello ok, session", hello["session_id"])

        # turn without audio -> quick "没听清"
        await ws.send(json.dumps({"type": "listen", "state": "start", "mode": "manual"}))
        await ws.send(json.dumps({"type": "listen", "state": "stop"}))
        msgs = []
        while True:
            raw = await asyncio.wait_for(ws.recv(), 5)
            if isinstance(raw, bytes):
                continue
            data = json.loads(raw)
            msgs.append(data)
            if data.get("type") == "tts" and data.get("state") == "stop":
                break
        sentence = next(m for m in msgs if m.get("state") == "sentence_start" and m.get("text"))
        print("empty-audio reply:", a2ui_text_of(sentence))

        # turn with audio (mock ASR) -> A2UI text + tts lifecycle
        packets = make_opus_packets(make_sine_pcm())
        if not packets:
            print("skip audio turn (PyAV not installed on this host)")
            return
        msgs = await ws_turn(ws, packets)
        stt = [m for m in msgs if isinstance(m, dict) and m.get("type") == "stt"]
        sentences = [
            m for m in msgs
            if isinstance(m, dict) and m.get("state") == "sentence_start" and m.get("text")
        ]
        binary = [m for m in msgs if isinstance(m, tuple)]
        assert stt and sentences, msgs
        print("user a2ui:", a2ui_text_of(stt[0])[:40], "| assistant bubbles:", len(sentences), "| audio frames:", len(binary))
        assert any(m.get("type") == "tts" and m.get("state") == "start" for m in msgs)
        assert msgs[-1].get("type") == "tts" and msgs[-1].get("state") == "stop"
        assert not a2ui_text_of(stt[0]).startswith("你："), a2ui_text_of(stt[0])
        user_doc = json.loads(stt[0]["text"])["updateComponents"]["components"]
        assert any(c.get("component") == "Bubble" and c.get("role") == "user" for c in user_doc), user_doc
        assistant_components = []
        for message in sentences:
            doc = json.loads(message["text"])  # must be valid A2UI JSON
            assistant_components += doc["updateComponents"]["components"]
        bubbles = [c for c in assistant_components if c.get("component") == "Bubble"]
        assert len(bubbles) == 1 and bubbles[0].get("role") == "assistant", assistant_components
        cards = [c for c in assistant_components if c.get("component") == "ResultCard"]
        print("assistant bubble ok | result cards:", len(cards))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", default="http://127.0.0.1:8000")
    parser.add_argument("--token", default="")
    args = parser.parse_args()
    base = args.base.rstrip("/")
    headers = {"Device-Id": DEVICE_ID, "Client-Id": "smoke-test"}

    health = httpx.get(f"{base}/health", timeout=5)
    print("health:", health.json())

    cfg = httpx.post(f"{base}/config", json={"board": "metalio", "app_version": "test"}, headers=headers, timeout=5)
    assert cfg.status_code == 200, cfg.text
    body = cfg.json()
    print("config:", body)
    ws_url = body["websocket"]["url"]
    if ws_url.startswith("http"):
        ws_url = ws_url.replace("https://", "wss://").replace("http://", "ws://")
    ws_headers = dict(headers)
    if body["websocket"].get("token"):
        ws_headers["Authorization"] = f"Bearer {body['websocket']['token']}"
    asyncio.run(ws_flow(ws_url, body["websocket"].get("token", ""), ws_headers))

    # checklist contract
    created = httpx.post(f"{base}/api/checklist/items", json={"title": "交电费", "planDate": "明天", "planTime": "9点"}, timeout=5).json()
    assert created["code"] == 0, created
    item = created["data"]
    print("todo created:", item)
    listed = httpx.get(f"{base}/api/checklist/items", timeout=5).json()
    assert listed["code"] == 0 and any(x["id"] == item["id"] for x in listed["data"])
    assert httpx.post(f"{base}/api/checklist/items/{item['id']}/complete", timeout=5).status_code == 200

    # recording upload (chunked) -> transcribe + minutes
    wav = io.BytesIO()
    with wave.open(wav, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(16000)
        wf.writeframes(make_sine_pcm(1.5))
    payload = wav.getvalue()
    init = httpx.post(
        f"{base}/api/files/upload/init",
        json={"kind": "recording", "name": "周会录音.wav", "size": len(payload), "sha256": hashlib.sha256(payload).hexdigest(), "duration_ms": 1500},
        headers=headers, timeout=5,
    ).json()
    assert init["code"] == 0, init
    upload_id = init["data"]["upload_id"]
    offset = 0
    for start in range(0, len(payload), 4096):
        chunk = payload[start:start + 4096]
        res = httpx.put(f"{base}/api/files/upload/{upload_id}?offset={offset}", content=chunk, timeout=5).json()
        assert res["code"] == 0, res
        offset += len(chunk)
    done = httpx.post(f"{base}/api/files/upload/{upload_id}/complete", headers=headers, timeout=10).json()
    assert done["code"] == 0, done
    file_id = done["data"]["id"]
    task_id = done["data"]["task_id"]
    print("uploaded file", file_id, "task", task_id)
    task = None
    for _ in range(100):
        task = httpx.get(f"{base}/api/tasks/{task_id}", timeout=5).json()["data"]
        if task["status"] in ("done", "failed"):
            break
        time.sleep(0.1)
    print("task:", task["status"], task["message"], task["result"])
    assert task["status"] == "done", task
    minutes_id = task["result"]["minutes_document_id"]
    doc = httpx.get(f"{base}/api/documents/{minutes_id}", timeout=5).json()["data"]
    print("minutes:", doc["title"], "blocks:", len(doc["blocks"]))
    for fmt in ("md", "txt", "docx"):
        res = httpx.get(f"{base}/api/documents/{minutes_id}/export?format={fmt}", timeout=5)
        assert res.status_code == 200 and len(res.content) > 10, fmt
        print(f"export {fmt}: {len(res.content)} bytes")
    files = httpx.get(f"{base}/api/files?device_id={DEVICE_ID}", timeout=5).json()["data"]
    assert any(f["id"] == file_id and f["status"] == "done" for f in files)
    print("ALL SMOKE CHECKS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

"""Live streaming upload test: raw PCM during recording -> incremental ASR -> resume at complete.

Runs against a locally started gateway with mock providers.
Usage: python scripts/test_live.py --base http://127.0.0.1:18001
"""
from __future__ import annotations

import argparse
import json
import time

import httpx


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", default="http://127.0.0.1:18001")
    args = parser.parse_args()
    base = args.base
    dev = {"Device-Id": "live-test", "Client-Id": "live-test"}
    name = "20261230_1500_实时测试.wav"
    r = httpx.post(
        base + "/api/files/upload/init",
        json={"kind": "recording", "name": name, "size": 0, "stream": "pcm16", "meta": {"live": True}},
        headers=dev,
        timeout=20,
    )
    print("init:", r.status_code, r.json())
    up = r.json()["data"]
    uid = up["upload_id"]

    total_seconds = 72
    seconds_per_chunk = 4
    chunk = b"\x01\x00" * (16000 * seconds_per_chunk)  # 4 s s16le mono
    offset = 0
    live_seen = None
    for idx in range(total_seconds // seconds_per_chunk):
        r = httpx.put(base + f"/api/files/upload/{uid}?offset={offset}", content=chunk, headers=dev, timeout=30)
        assert r.status_code == 200, (r.status_code, r.text[:200])
        offset += len(chunk)
        live_seen = r.json()["data"].get("live")
        if idx in (0, 2, 6):
            print(f"  after {offset//32000}s live={live_seen}")
        time.sleep(0.12)

    # wait until at least one live window was committed
    deadline = time.time() + 8
    status = {}
    while time.time() < deadline:
        status = httpx.get(base + f"/api/files/upload/{uid}/status", timeout=10).json()["data"]
        if status["live"]["processed_ms"] >= 20000:
            break
        time.sleep(0.1)
    print("status before complete:", status)
    assert status["live"]["processed_ms"] >= 20000, status
    assert status["live"]["chars"] > 0, status

    r = httpx.post(base + f"/api/files/upload/{uid}/complete", json={"mime": "audio/wav"}, headers=dev, timeout=30)
    payload = r.json()
    print("complete:", r.status_code, {k: payload["data"].get(k) for k in ("id", "name", "size", "duration_ms", "task_id")})
    assert payload["code"] == 0, payload
    record = payload["data"]
    assert record["size"] == offset + 44, (record["size"], offset + 44)
    assert abs(record["duration_ms"] - total_seconds * 1000) < 2000, record["duration_ms"]
    task_id = record["task_id"]
    assert task_id

    t0 = time.time()
    task = None
    while time.time() - t0 < 30:
        task = httpx.get(base + f"/api/tasks/{task_id}", timeout=10).json()["data"]
        if task["status"] in ("done", "failed"):
            break
        time.sleep(0.2)
    print("task:", task["status"], task["message"], task.get("result"))
    assert task["status"] == "done", task
    transcript_doc = httpx.get(base + f"/api/documents/{task['result']['transcript_document_id']}", timeout=10).json()["data"]
    text = "".join(b.get("text", "") for b in transcript_doc["blocks"])
    print("transcript:", text[:120], "... occurrences:", text.count("测试内容"))
    # live windows + tail are each transcribed by mock ASR -> multiple repetitions prove reuse
    assert text.count("测试内容") >= 2, text

    # abort endpoint: start another stream upload, then DELETE cleans up
    r = httpx.post(
        base + "/api/files/upload/init",
        json={"kind": "recording", "name": "abort.wav", "size": 0, "stream": "pcm16"},
        headers=dev,
        timeout=20,
    )
    uid2 = r.json()["data"]["upload_id"]
    httpx.put(base + f"/api/files/upload/{uid2}?offset=0", content=b"\x00\x00" * 32000, headers=dev, timeout=20)
    d = httpx.delete(base + f"/api/files/upload/{uid2}", timeout=10)
    assert d.status_code == 200, d.text
    gone = httpx.get(base + f"/api/files/upload/{uid2}/status", timeout=10)
    assert gone.status_code == 404, gone.status_code
    print("LIVE TEST PASSED")


if __name__ == "__main__":
    main()

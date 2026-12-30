"""Stream a real PCM recording to the public gateway and verify live transcription.

Usage: python scripts/live_remote_check.py --base https://ai.kiazoldyck.site:56667 --pcm file.pcm
"""
from __future__ import annotations

import argparse
import time
from pathlib import Path

import httpx


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", required=True)
    parser.add_argument("--pcm", required=True)
    parser.add_argument("--name", default="")
    args = parser.parse_args()
    base = args.base.rstrip("/")
    pcm = Path(args.pcm).read_bytes()
    seconds = len(pcm) / 32000
    name = args.name or (time.strftime("%Y%m%d_%H%M") + "_边录边传测试.wav")
    dev = {"Device-Id": "live-remote-test", "Client-Id": "live-remote-test"}
    print(f"audio: {seconds:.1f}s, name: {name}")

    r = httpx.post(
        base + "/api/files/upload/init",
        json={"kind": "recording", "name": name, "size": 0, "stream": "pcm16", "meta": {"live": True}},
        headers=dev,
        timeout=20,
    )
    print("init:", r.status_code, r.json())
    assert r.status_code == 200 and r.json()["code"] == 0, r.text[:300]
    uid = r.json()["data"]["upload_id"]

    chunk = b"\x00\x00" * (16000 * 4)  # 4 s
    offset = 0
    last_chars = 0
    t0 = time.time()
    while offset < len(pcm):
        data = pcm[offset:offset + len(chunk)]
        r = httpx.put(base + f"/api/files/upload/{uid}?offset={offset}", content=data, headers=dev, timeout=60)
        if r.status_code != 200:
            print("put failed:", r.status_code, r.text[:300])
            raise SystemExit(1)
        offset += len(data)
        live = r.json()["data"].get("live") or {}
        if live.get("chars", 0) != last_chars:
            last_chars = live.get("chars", 0)
            print(f"  [{time.time()-t0:5.1f}s] uploaded {offset//32000:2d}s live: chars={last_chars} processed={live.get('processed_ms',0)/1000:.0f}s tail={live.get('tail','')[-40:]!r}")
        time.sleep(0.4)

    # 等待后台窗口转写追上（最多 90 秒），再收尾
    deadline = time.time() + 90
    status = {}
    while time.time() < deadline:
        status = httpx.get(base + f"/api/files/upload/{uid}/status", timeout=20).json()["data"]
        live = status["live"]
        if live["processed_ms"] >= min(int(seconds * 1000) - 5000, 50000):
            break
        time.sleep(2)
    print("status before complete:", status)
    live = status["live"]
    assert live["chars"] > 0, status

    t_complete = time.time()
    r = httpx.post(base + f"/api/files/upload/{uid}/complete", json={"mime": "audio/wav"}, headers=dev, timeout=60)
    payload = r.json()
    print("complete:", r.status_code, {k: payload["data"].get(k) for k in ("id", "size", "duration_ms", "task_id")})
    assert payload["code"] == 0, payload
    record = payload["data"]
    assert record["size"] == len(pcm) + 44, (record["size"], len(pcm) + 44)
    task_id = record["task_id"]

    task = None
    while time.time() - t_complete < 180:
        task = httpx.get(base + f"/api/tasks/{task_id}", timeout=20).json()["data"]
        print(f"  task {task['status']} {task['progress']:.2f} {task['message']}")
        if task["status"] in ("done", "failed"):
            break
        time.sleep(3)
    print(f"task finished in {time.time()-t_complete:.1f}s:", task["status"], task.get("result"))
    assert task["status"] == "done", task
    doc = httpx.get(base + f"/api/documents/{task['result']['transcript_document_id']}", timeout=20).json()["data"]
    text = "".join(b.get("text", "") for b in doc["blocks"])
    print("transcript:", text[:260].replace("\n", " "))
    assert len(text) > 30, text
    mdoc = httpx.get(base + f"/api/documents/{task['result']['minutes_document_id']}", timeout=20).json()["data"]
    print("minutes title:", mdoc["title"])
    print("minutes blocks:", [(b.get("type"), (b.get("text") or "")[:60]) for b in mdoc["blocks"][:5]])
    print("LIVE REMOTE CHECK PASSED")


if __name__ == "__main__":
    main()

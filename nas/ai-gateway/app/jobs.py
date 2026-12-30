"""Durable background task queue (SQLite-backed, single asyncio worker).

Long-running work (recording transcription + minutes) runs here so it never
blocks the realtime voice channel. Tasks survive restarts: queued/running rows
are requeued on startup. Results are retrievable by the device via /api/tasks.
"""
from __future__ import annotations

import asyncio
import traceback
from typing import Awaitable, Callable

from .db import connect, dumps, loads, new_id, now_iso

JobHandler = Callable[[dict, "JobManager"], Awaitable[dict | None]]


class JobManager:
    def __init__(self) -> None:
        self._handlers: dict[str, JobHandler] = {}
        self._queue: asyncio.Queue[str] | None = None
        self._worker: asyncio.Task | None = None

    def register(self, kind: str, handler: JobHandler) -> None:
        self._handlers[kind] = handler

    async def start(self) -> None:
        self._queue = asyncio.Queue()
        with connect() as con:
            rows = con.execute(
                "SELECT id FROM tasks WHERE status IN ('queued','running') ORDER BY created_at"
            ).fetchall()
            for row in rows:
                con.execute("UPDATE tasks SET status='queued', updated_at=? WHERE id=?", (now_iso(), row["id"]))
                self._queue.put_nowait(row["id"])
        self._worker = asyncio.create_task(self._run(), name="job-worker")

    async def stop(self) -> None:
        if self._worker is not None:
            self._worker.cancel()
            try:
                await self._worker
            except (asyncio.CancelledError, Exception):
                pass
            self._worker = None
        self._queue = None

    def submit(self, kind: str, device_id: str, payload: dict) -> str:
        task_id = new_id("k")
        ts = now_iso()
        with connect() as con:
            con.execute(
                "INSERT INTO tasks(id, device_id, kind, status, progress, message, payload, result, created_at, updated_at) "
                "VALUES(?,?,?,?,?,?,?,?,?,?)",
                (task_id, device_id or "", kind, "queued", 0.0, "排队中", dumps(payload), "{}", ts, ts),
            )
        if self._queue is not None:
            self._queue.put_nowait(task_id)
        return task_id

    async def _run(self) -> None:
        assert self._queue is not None
        while True:
            task_id = await self._queue.get()
            task = get_task(task_id)
            if not task or task["status"] not in ("queued", "running"):
                continue
            handler = self._handlers.get(task["kind"])
            if handler is None:
                self._update(task_id, status="failed", message=f"未知任务类型：{task['kind']}")
                continue
            self._update(task_id, status="running", progress=0.05, message="处理中")
            try:
                result = await handler(task, self)
                self._update(task_id, status="done", progress=1.0, message="完成", result=result or {})
            except asyncio.CancelledError:
                self._update(task_id, status="queued", message="服务重启，稍后继续")
                raise
            except Exception as exc:  # noqa: BLE001
                traceback.print_exc()
                self._update(task_id, status="failed", message=str(exc)[:200])

    def _update(self, task_id: str, *, status: str | None = None, progress: float | None = None,
                message: str | None = None, result: dict | None = None) -> None:
        sets, params = ["updated_at=?"], [now_iso()]
        if status is not None:
            sets.append("status=?")
            params.append(status)
        if progress is not None:
            sets.append("progress=?")
            params.append(float(progress))
        if message is not None:
            sets.append("message=?")
            params.append(message[:200])
        if result is not None:
            sets.append("result=?")
            params.append(dumps(result))
        params.append(task_id)
        with connect() as con:
            con.execute(f"UPDATE tasks SET {', '.join(sets)} WHERE id=?", params)

    def update(self, task_id: str, *, progress: float | None = None, message: str | None = None) -> None:
        self._update(task_id, progress=progress, message=message)


def _row_to_task(row) -> dict:
    return {
        "id": row["id"],
        "device_id": row["device_id"],
        "kind": row["kind"],
        "status": row["status"],
        "progress": row["progress"],
        "message": row["message"],
        "payload": loads(row["payload"], {}),
        "result": loads(row["result"], {}),
        "created_at": row["created_at"],
        "updated_at": row["updated_at"],
    }


def get_task(task_id: str) -> dict | None:
    with connect() as con:
        row = con.execute("SELECT * FROM tasks WHERE id=?", (task_id,)).fetchone()
    return _row_to_task(row) if row else None


def list_tasks(device_id: str | None = None, limit: int = 20) -> list[dict]:
    with connect() as con:
        if device_id:
            rows = con.execute(
                "SELECT * FROM tasks WHERE device_id=? ORDER BY created_at DESC LIMIT ?",
                (device_id, max(1, min(limit, 100))),
            ).fetchall()
        else:
            rows = con.execute("SELECT * FROM tasks ORDER BY created_at DESC LIMIT ?", (max(1, min(limit, 100)),)).fetchall()
    return [_row_to_task(r) for r in rows]

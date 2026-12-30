"""Extensible tool registry (MCP-style cards) + confirmation metadata.

Every capability the AI can invoke is a ToolSpec with a JSON schema, a risk
level and a confirmation policy. New features (print, smart home, ...) register
here without touching the dialog engine. Execution is audited.
"""
from __future__ import annotations

import json
import time
from dataclasses import dataclass, field
from typing import Awaitable, Callable

from .db import connect, dumps, now_iso

ToolHandler = Callable[["ToolContext", dict], Awaitable[str]]


@dataclass
class ToolContext:
    device_id: str
    source: str = "voice"  # voice | http | job


@dataclass
class ToolSpec:
    name: str
    description: str
    parameters: dict
    handler: ToolHandler
    risk: str = "read"  # read | write | dangerous
    confirm: str = "auto"  # auto | screen | voice
    timeout_s: float = 20.0
    extra: dict = field(default_factory=dict)

    def openai_schema(self) -> dict:
        return {
            "type": "function",
            "function": {"name": self.name, "description": self.description, "parameters": self.parameters},
        }


class ToolRegistry:
    def __init__(self) -> None:
        self._tools: dict[str, ToolSpec] = {}

    def register(self, spec: ToolSpec) -> None:
        self._tools[spec.name] = spec

    def get(self, name: str) -> ToolSpec | None:
        return self._tools.get(name)

    def specs(self) -> list[ToolSpec]:
        return list(self._tools.values())

    def schemas(self) -> list[dict]:
        return [spec.openai_schema() for spec in self._tools.values()]

    async def execute(self, name: str, arguments: dict, ctx: ToolContext) -> str:
        started = time.perf_counter()
        status = "ok"
        spec = self._tools.get(name)
        if spec is None:
            status = "unknown_tool"
            result = f"错误：未知工具 {name}"
        else:
            try:
                result = await spec.handler(ctx, arguments or {})
            except Exception as exc:  # noqa: BLE001 - tool failures go back to the model
                status = "error"
                result = f"错误：{exc}"
        latency = int((time.perf_counter() - started) * 1000)
        try:
            with connect() as con:
                con.execute(
                    "INSERT INTO audit(ts, device_id, tool, args, result, status, latency_ms) VALUES(?,?,?,?,?,?,?)",
                    (
                        now_iso(),
                        ctx.device_id,
                        name,
                        json.dumps(arguments or {}, ensure_ascii=False)[:500],
                        result[:500],
                        status,
                        latency,
                    ),
                )
        except Exception:
            pass
        return result


def schema(properties: dict | None = None, required: list[str] | None = None) -> dict:
    return {
        "type": "object",
        "properties": properties or {},
        "required": required or [],
    }

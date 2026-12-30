"""LLM client: OpenAI-compatible streaming chat with tool calls + JSON helper.

A deterministic mock provider keeps the whole gateway runnable without API keys
(M0: verify device protocol wiring before plugging in the real model).
"""
from __future__ import annotations

import json
import re
from typing import AsyncIterator

from .config import Settings


class LLMError(Exception):
    pass


class LLMClient:
    def __init__(self, settings: Settings):
        self.settings = settings
        self.provider = settings.resolved_llm_provider()

    async def stream_chat(self, messages: list[dict], tools: list[dict] | None = None) -> AsyncIterator[tuple[str, object]]:
        """Yield ("text", str) deltas, then ("tool_calls", list[dict]) and/or ("done", None)."""
        if self.provider == "mock":
            async for item in self._stream_mock(messages):
                yield item
            return
        async for item in self._stream_openai(messages, tools):
            yield item

    async def _stream_mock(self, messages: list[dict]) -> AsyncIterator[tuple[str, object]]:
        last_user = ""
        for message in reversed(messages):
            if message.get("role") == "user":
                last_user = message.get("content", "")
                break
        if messages and messages[-1].get("role") == "tool":
            text = "已经处理好了。"
        else:
            text = f"我收到了：{last_user}。当前网关还没有配置大模型密钥，这是演示回复。"
        yield ("text", text)
        yield ("done", None)

    async def _stream_openai(self, messages: list[dict], tools: list[dict] | None) -> AsyncIterator[tuple[str, object]]:
        import httpx  # type: ignore

        url = f"{self.settings.llm_base_url}/chat/completions"
        headers = {"Authorization": f"Bearer {self.settings.llm_api_key}", "Content-Type": "application/json"}
        payload: dict = {
            "model": self.settings.llm_model,
            "messages": messages,
            "stream": True,
            "temperature": self.settings.llm_temperature,
            "max_tokens": self.settings.llm_max_tokens,
        }
        if tools:
            payload["tools"] = tools
            payload["tool_choice"] = "auto"

        tool_acc: dict[int, dict] = {}
        timeout = httpx.Timeout(self.settings.llm_timeout_s, connect=10.0)
        try:
            async with httpx.AsyncClient(timeout=timeout) as client:
                async with client.stream("POST", url, headers=headers, json=payload) as response:
                    if response.status_code != 200:
                        body = (await response.aread()).decode("utf-8", "ignore")[:300]
                        raise LLMError(f"LLM HTTP {response.status_code}: {body}")
                    async for line in response.aiter_lines():
                        if not line or not line.startswith("data:"):
                            continue
                        data = line[5:].strip()
                        if data == "[DONE]":
                            break
                        try:
                            chunk = json.loads(data)
                        except ValueError:
                            continue
                        choices = chunk.get("choices") or []
                        if not choices:
                            continue
                        delta = choices[0].get("delta") or {}
                        content = delta.get("content")
                        if content:
                            yield ("text", content)
                        for tc in delta.get("tool_calls") or []:
                            index = int(tc.get("index", 0))
                            entry = tool_acc.setdefault(index, {"id": "", "name": "", "arguments": ""})
                            if tc.get("id"):
                                entry["id"] = tc["id"]
                            fn = tc.get("function") or {}
                            if fn.get("name"):
                                entry["name"] += fn["name"]
                            if fn.get("arguments"):
                                entry["arguments"] += fn["arguments"]
        except httpx.HTTPError as exc:
            raise LLMError(f"LLM request failed: {exc}") from exc

        if tool_acc:
            calls = []
            for index in sorted(tool_acc):
                entry = tool_acc[index]
                try:
                    args = json.loads(entry["arguments"] or "{}")
                except ValueError:
                    args = {}
                calls.append({"id": entry["id"] or f"call_{index}", "name": entry["name"], "arguments": args})
            yield ("tool_calls", calls)
        yield ("done", None)

    async def complete_json(self, system: str, user: str) -> dict | None:
        """Non-streaming JSON-mode completion used for minutes generation."""
        if self.provider == "mock":
            return None
        import httpx  # type: ignore

        url = f"{self.settings.llm_base_url}/chat/completions"
        headers = {"Authorization": f"Bearer {self.settings.llm_api_key}", "Content-Type": "application/json"}
        payload = {
            "model": self.settings.llm_model,
            "messages": [{"role": "system", "content": system}, {"role": "user", "content": user}],
            "stream": False,
            "temperature": 0.2,
            "max_tokens": 2500,
            "response_format": {"type": "json_object"},
        }
        timeout = httpx.Timeout(max(self.settings.llm_timeout_s, 90.0), connect=10.0)
        try:
            async with httpx.AsyncClient(timeout=timeout) as client:
                response = await client.post(url, headers=headers, json=payload)
                if response.status_code != 200:
                    return None
                data = response.json()
            text = data["choices"][0]["message"]["content"]
        except Exception:
            return None
        return parse_json_object(text)


def parse_json_object(text: str) -> dict | None:
    if not text:
        return None
    text = text.strip()
    fenced = re.search(r"```(?:json)?\s*(\{.*\})\s*```", text, re.S)
    if fenced:
        text = fenced.group(1)
    try:
        value = json.loads(text)
    except ValueError:
        start, end = text.find("{"), text.rfind("}")
        if start < 0 or end <= start:
            return None
        try:
            value = json.loads(text[start:end + 1])
        except ValueError:
            return None
    return value if isinstance(value, dict) else None

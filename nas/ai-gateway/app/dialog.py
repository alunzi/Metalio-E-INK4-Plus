"""Dialog engine: LLM streaming + tool calls + sentence-level TTS pipeline.

Transport-agnostic: the WebSocket session implements TurnSink; tests can use a
recording sink. Each spoken sentence is shown as its own A2UI message.
"""
from __future__ import annotations

import asyncio
import json
import re
from datetime import date as date_cls
from typing import Protocol

from . import db
from .a2ui import a2ui_result_card
from .config import Settings
from .timeutil import now_local
from .llm import LLMClient
from .tool_registry import ToolContext, ToolRegistry
from .tts import Tts

MAX_TOOL_ROUNDS = 3


class TurnSink(Protocol):
    async def user_text(self, text: str) -> None: ...

    async def start_speaking(self) -> None: ...

    async def sentence(self, text: str, pcm: bytes) -> None: ...

    async def stop_speaking(self) -> None: ...


class SentenceSplitter:
    TERMINATORS = "。！？!?；;\n"
    SOFT_BREAKS = "，,、：:"

    def __init__(self, max_len: int = 90):
        self.buf = ""
        self.max_len = max_len

    def feed(self, delta: str) -> list[str]:
        self.buf += delta
        out: list[str] = []
        while True:
            idx = self._first_terminator()
            if idx < 0:
                break
            piece = self.buf[: idx + 1].strip()
            self.buf = self.buf[idx + 1 :].lstrip()
            if piece:
                out.append(piece)
        while len(self.buf) > self.max_len:
            cut = max(self.buf.rfind(ch, 0, self.max_len) for ch in self.SOFT_BREAKS)
            cut = cut + 1 if cut > 20 else self.max_len
            piece = self.buf[:cut].strip()
            self.buf = self.buf[cut:].lstrip()
            if piece:
                out.append(piece)
        return out

    def flush(self) -> list[str]:
        rest = self.buf.strip()
        self.buf = ""
        return [rest] if rest else []

    def _first_terminator(self) -> int:
        positions = [self.buf.find(ch) for ch in self.TERMINATORS]
        positions = [p for p in positions if p >= 0]
        return min(positions) if positions else -1


def system_prompt(device_id: str) -> str:
    now = now_local()
    weekday = "一二三四五六日"[now.weekday()]
    return (
        "你是运行在 Metalio 墨水屏设备上的中文语音助手「小墨」。"
        f"现在是 {now.strftime('%Y-%m-%d %H:%M')}（星期{weekday}，北京时间），设备编号 {device_id}。\n"
        "回答要求：\n"
        "1. 用中文口语，先给结论，简短直接，通常不超过 80 字；用户明确要求详细时再展开。\n"
        "2. 你的回答会被朗读并显示在墨水屏上：用完整短句，不要使用 Markdown、表格、表情符号或链接。\n"
        "3. 你具备通用知识，可以直接回答常识、知识、计算、写作等一般问题；不要声称自己只能记待办、查录音。\n"
        "4. 涉及今天/近期新闻、时事、国际局势、财经科技动态时，先调用 search_news 查 NAS 今日头条；"
        "需要细节再调用 get_news_article；工具没有相关报道就如实说今天新闻里没有，不要编造或说设备没有新闻功能。\n"
        "5. 用户要记待办、查待办、完成或删除待办时，必须先调用待办工具，再根据工具结果回答；不要编造待办编号。\n"
        "6. 用户问录音、设备文件或会议纪要时，使用设备文件与文档工具查询，不要凭空猜测内容。\n"
        "7. 只使用系统提供的工具，不要声称完成了没有调用工具的操作；不确定的事就直说。\n"
        "8. 回答待办时只提最重要的一两条，不要说“根据工具返回的 JSON”之类的话。\n"
        "9. 用户输入来自语音识别，可能把词听成同音字（例如「阅读器」听成「月度器」、「待办」听成「代办」）；请按上下文和常识理解并纠正，写进待办等工具参数时用正确词，无法确定时按最合理的常用词理解。\n"
        "10. 如果用户问你是哪个模型，可以如实说明你是通过 NAS 网关接入 DeepSeek 大模型的中文语音助手「小墨」。"
    )


def _clean_text(value) -> str:
    return re.sub(r"\s+", " ", str(value or "")).strip()


def _todo_when_text(item: dict) -> str:
    """Format planDate/planTime for the result card: 今天/明天/MM-DD + HH:MM."""
    raw_date = str(item.get("planDate") or "").strip()
    time_text = str(item.get("planTime") or "").strip()
    day_text = ""
    if raw_date:
        try:
            parsed = date_cls.fromisoformat(raw_date)
            today = now_local().date()
            delta = (parsed - today).days
            if delta == 0:
                day_text = "今天"
            elif delta == 1:
                day_text = "明天"
            elif delta == 2:
                day_text = "后天"
            elif parsed.year == today.year:
                day_text = parsed.strftime("%m-%d")
            else:
                day_text = parsed.isoformat()
        except ValueError:
            day_text = raw_date
    if day_text and time_text:
        return f"{day_text} {time_text}"
    return day_text or time_text or "未设时间"


def tool_result_card(name: str, result: str) -> str | None:
    """Build an A2UI ResultCard for structured tool results (checklist tools)."""
    try:
        data = json.loads(result)
    except (TypeError, ValueError):
        return None
    if not isinstance(data, dict) or not data.get("ok"):
        return None
    item = data.get("item") if isinstance(data.get("item"), dict) else None
    if name == "add_todo" and item:
        return a2ui_result_card(str(item.get("title") or ""), _todo_when_text(item), "待办", done=False)
    if name == "complete_todo" and item:
        return a2ui_result_card(str(item.get("title") or ""), "已完成", "完成", done=True)
    return None


class DialogEngine:
    def __init__(self, settings: Settings, llm: LLMClient, tts: Tts, registry: ToolRegistry):
        self.settings = settings
        self.llm = llm
        self.tts = tts
        self.registry = registry

    def _history_key(self, device_id: str) -> str:
        return f"history:{device_id}"

    def _load_history(self, device_id: str) -> list[dict]:
        raw = db.kv_get(self._history_key(device_id), [])
        if not isinstance(raw, list):
            return []
        return [m for m in raw if isinstance(m, dict) and m.get("role") in ("user", "assistant")]

    def _save_history(self, device_id: str, messages: list[dict]) -> None:
        limit = self.settings.history_turns * 2
        db.kv_set(self._history_key(device_id), messages[-limit:])

    async def handle_turn(self, device_id: str, user_text: str, sink: TurnSink) -> None:
        user_text = (user_text or "").strip()
        if not user_text:
            return
        await sink.user_text(user_text)

        messages: list[dict] = [
            {"role": "system", "content": system_prompt(device_id)},
            *self._load_history(device_id),
            {"role": "user", "content": user_text},
        ]
        queue: asyncio.Queue[str | None] = asyncio.Queue()
        cancelled = False

        async def speak_consumer() -> None:
            while True:
                sentence = await queue.get()
                if sentence is None:
                    return
                pcm = await self.tts.synthesize(sentence)
                await sink.sentence(sentence, pcm)

        consumer = asyncio.create_task(speak_consumer())
        answer = ""
        spoke = False
        try:
            await sink.start_speaking()
            for _round in range(MAX_TOOL_ROUNDS):
                splitter = SentenceSplitter()
                round_text = ""
                tool_calls: list[dict] | None = None
                async for kind, payload in self.llm.stream_chat(messages, self.registry.schemas()):
                    if kind == "text":
                        round_text += str(payload)
                        for sentence in splitter.feed(str(payload)):
                            queue.put_nowait(sentence)
                            spoke = True
                    elif kind == "tool_calls":
                        tool_calls = payload  # type: ignore[assignment]
                for sentence in splitter.flush():
                    queue.put_nowait(sentence)
                    spoke = True

                if tool_calls:
                    messages.append(
                        {
                            "role": "assistant",
                            "content": round_text or None,
                            "tool_calls": [
                                {
                                    "id": call["id"],
                                    "type": "function",
                                    "function": {
                                        "name": call["name"],
                                        "arguments": json.dumps(call["arguments"], ensure_ascii=False),
                                    },
                                }
                                for call in tool_calls
                            ],
                        }
                    )
                    for call in tool_calls:
                        result = await self.registry.execute(
                            call["name"], call["arguments"], ToolContext(device_id=device_id, source="voice")
                        )
                        messages.append({"role": "tool", "tool_call_id": call["id"], "content": result})
                        card = tool_result_card(call["name"], result)
                        card_sink = getattr(sink, "tool_card", None)
                        if card and card_sink is not None:
                            await card_sink(card)
                    answer += round_text
                    continue
                answer += round_text
                break

            if not spoke:
                fallback = "抱歉，我这次没有想好怎么回答，请再问一次。"
                answer = answer or fallback
                queue.put_nowait(fallback)
            queue.put_nowait(None)
            await consumer
        except asyncio.CancelledError:
            cancelled = True
            consumer.cancel()
            raise
        except Exception:
            consumer.cancel()
            if not spoke:
                try:
                    await sink.sentence("服务暂时不可用，请稍后再试。", b"")
                except Exception:
                    pass
            answer = answer or ""
        finally:
            if not cancelled:
                try:
                    await sink.stop_speaking()
                except Exception:
                    pass
            if answer.strip():
                history = self._load_history(device_id)
                history.append({"role": "user", "content": user_text})
                history.append({"role": "assistant", "content": answer.strip()})
                self._save_history(device_id, history)

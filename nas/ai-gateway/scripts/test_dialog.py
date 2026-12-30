"""Logic test: LLM tool-calling loop, checklist tools, history, A2UI sentence flow.

Runs without network/PyAV/FastAPI. Usage: python scripts/test_dialog.py
"""
from __future__ import annotations

import asyncio
import json
import os
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
os.environ.setdefault("DATA_DIR", tempfile.mkdtemp(prefix="ai-gateway-test-"))
os.environ["ASR_PROVIDER"] = "mock"
os.environ["TTS_PROVIDER"] = "mock"
os.environ["LLM_PROVIDER"] = "mock"

from app import checklist, db, devices  # noqa: E402
from app.config import get_settings  # noqa: E402
from app.dialog import DialogEngine, SentenceSplitter  # noqa: E402
from app.tool_registry import ToolContext  # noqa: E402


class FakeLLM:
    """Round 1: asks to add a todo; round 2: answers using the tool result."""

    def __init__(self):
        self.round = 0

    async def stream_chat(self, messages, tools):
        self.round += 1
        if self.round == 1:
            yield ("text", "好的，")
            yield ("tool_calls", [{"id": "call_1", "name": "add_todo", "arguments": {"title": "交电费", "plan_date": "明天", "plan_time": "9点"}}])
            yield ("done", None)
        elif self.round == 2:
            tool_content = messages[-1]["content"]
            assert "交电费" in tool_content, tool_content
            yield ("text", "已经记下了。明天上午九点交电费。")
            yield ("done", None)
        else:
            yield ("text", "好的。")
            yield ("done", None)


class FakeTts:
    async def synthesize(self, text):
        return b""


class RecordingSink:
    def __init__(self):
        self.events = []

    async def user_text(self, text):
        self.events.append(("user", text))

    async def tool_card(self, payload):
        self.events.append(("card", payload))

    async def start_speaking(self):
        self.events.append(("start", ""))

    async def sentence(self, text, pcm):
        self.events.append(("sentence", text))

    async def stop_speaking(self):
        self.events.append(("stop", ""))


async def main():
    db.init_db()
    devices.ensure_storage_dirs()
    from app import builtin_tools

    registry = builtin_tools.build_registry()
    engine = DialogEngine(get_settings(), FakeLLM(), FakeTts(), registry)
    sink = RecordingSink()
    await engine.handle_turn("dev-test", "明天九点提醒我交电费", sink)
    print("events:", sink.events)
    assert sink.events[0] == ("user", "明天九点提醒我交电费")
    assert sink.events[1] == ("start", "")
    assert sink.events[-1] == ("stop", "")
    sentences = [t for kind, t in sink.events if kind == "sentence"]
    assert sentences == ["好的，", "已经记下了。", "明天上午九点交电费。"], sentences
    cards = [json.loads(payload) for kind, payload in sink.events if kind == "card"]
    assert len(cards) == 1, cards
    card_comp = cards[0]["updateComponents"]["components"][1]
    assert card_comp["component"] == "ResultCard" and card_comp["title"] == "交电费", card_comp
    assert card_comp["badge"] == "待办" and card_comp["icon"] == "todo", card_comp
    print("tool card:", card_comp)
    items = checklist.list_items()
    assert len(items) == 1 and items[0]["title"] == "交电费" and items[0]["planTime"] == "09:00", items
    print("todo after tool:", items[0])

    # complete via tool handler (title keyword) and verify
    ctx = ToolContext(device_id="dev-test", source="voice")
    result = await registry.execute("complete_todo", {"title": "电费"}, ctx)
    print("complete_todo ->", result)
    assert '"ok": true' in result and checklist.list_items()[0]["status"] == "done"

    # device file tools are scoped to the owning device
    path = Path(tempfile.mkdtemp()) / "note.txt"
    path.write_text("hello", encoding="utf-8")
    rec = devices.create_file_record(device_id="dev-test", kind="note", name="note.txt", path=path, size=5)
    out = await registry.execute("get_device_file", {"id": rec["id"]}, ctx)
    other = await registry.execute("get_device_file", {"id": rec["id"]}, ToolContext(device_id="other"))
    assert '"ok": true' in out and '"ok": false' in other
    print("device files scoped ok")

    # sentence splitter streaming
    splitter = SentenceSplitter()
    assert splitter.feed("你好。世界") == ["你好。"]
    assert splitter.flush() == ["世界"]

    # history was persisted for follow-up context
    assert db.kv_get("history:dev-test"), "history missing"
    print("ALL DIALOG TESTS PASSED")


if __name__ == "__main__":
    asyncio.run(main())

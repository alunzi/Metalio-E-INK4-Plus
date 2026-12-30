"""A2UI (updateComponents) builders accepted by the Metalio assistant page.

Baiwen mode only renders messages that are A2UI JSON; plain text is dropped.
Every server-originated display string (stt / tts.sentence_start) must go through here.
"""
from __future__ import annotations

import json

MAX_MESSAGE_BYTES = 24 * 1024


def a2ui_text(text: str, *, variant: str = "body", bold: bool = False) -> str:
    """One paragraph as a Column(root) -> Text component."""
    text = text[:6000]
    comp: dict = {"id": "t1", "component": "Text", "text": text, "variant": variant}
    if bold:
        comp["bold"] = True
    doc = {
        "updateComponents": {
            "root": "root",
            "components": [
                {"id": "root", "component": "Column", "children": ["t1"]},
                comp,
            ],
        }
    }
    payload = json.dumps(doc, ensure_ascii=False, separators=(",", ":"))
    if len(payload.encode("utf-8")) > MAX_MESSAGE_BYTES:
        # Text is already capped; this is a safety net for pathological input.
        comp["text"] = text[:1500]
        payload = json.dumps(doc, ensure_ascii=False, separators=(",", ":"))
    return payload


def a2ui_lines(title: str, lines: list[str]) -> str:
    """A Card-like list: bold title paragraph plus one paragraph per line."""
    comps: list[dict] = []
    children: list[str] = []
    if title:
        comps.append({"id": "h", "component": "Text", "text": title[:200], "variant": "heading", "bold": True})
        children.append("h")
    for idx, line in enumerate(lines[:24]):
        cid = f"l{idx}"
        comps.append({"id": cid, "component": "Text", "text": line[:400], "variant": "body"})
        children.append(cid)
    doc = {
        "updateComponents": {
            "root": "root",
            "components": [{"id": "root", "component": "Column", "children": children}, *comps],
        }
    }
    return json.dumps(doc, ensure_ascii=False, separators=(",", ":"))

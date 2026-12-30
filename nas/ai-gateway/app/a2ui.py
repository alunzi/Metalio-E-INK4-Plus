"""A2UI (updateComponents) builders accepted by the Metalio assistant page.

Baiwen mode only renders messages that are A2UI JSON; plain text is dropped.
Every server-originated display string (stt / tts.sentence_start) must go through here.

Display layout (assistant bubble redesign):
- user text -> Bubble(role="user") wrapping Text; right aligned, black fill, white text
- assistant reply -> Bubble(role="assistant") wrapping Text; left aligned, outlined + avatar
- tool result -> ResultCard (title/subtitle/badge/icon) rendered as an independent card
"""
from __future__ import annotations

import json

MAX_MESSAGE_BYTES = 24 * 1024


def _dumps(doc: dict) -> str:
    return json.dumps(doc, ensure_ascii=False, separators=(",", ":"))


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
    payload = _dumps(doc)
    if len(payload.encode("utf-8")) > MAX_MESSAGE_BYTES:
        # Text is already capped; this is a safety net for pathological input.
        comp["text"] = text[:1500]
        payload = _dumps(doc)
    return payload


def a2ui_bubble(texts: str | list[str], role: str) -> str:
    """A speech bubble: Column(root) -> Bubble(role) -> Text children."""
    role = "user" if role == "user" else "assistant"
    parts = [texts] if isinstance(texts, str) else list(texts)
    comps: list[dict] = []
    child_ids: list[str] = []
    for idx, text in enumerate(parts[:8]):
        cid = f"t{idx}"
        child_ids.append(cid)
        comps.append({"id": cid, "component": "Text", "text": str(text)[:6000], "variant": "body"})
    if not comps:
        comps.append({"id": "t0", "component": "Text", "text": "", "variant": "body"})
        child_ids.append("t0")
    doc = {
        "updateComponents": {
            "root": "root",
            "components": [
                {"id": "root", "component": "Column", "children": ["b1"]},
                {"id": "b1", "component": "Bubble", "role": role, "children": child_ids},
                *comps,
            ],
        }
    }
    payload = _dumps(doc)
    if len(payload.encode("utf-8")) > MAX_MESSAGE_BYTES:
        for comp in comps:
            if len(comp["text"]) > 1500:
                comp["text"] = comp["text"][:1500]
        payload = _dumps(doc)
    return payload


def a2ui_user_bubble(text: str) -> str:
    return a2ui_bubble(text, "user")


def a2ui_assistant_bubble(text: str) -> str:
    return a2ui_bubble(text, "assistant")


def a2ui_result_card(title: str, subtitle: str = "", badge: str = "", *, done: bool = False) -> str:
    """Structured tool result card rendered below the assistant bubble."""
    card: dict = {
        "id": "c1",
        "component": "ResultCard",
        "icon": "done" if done else "todo",
        "title": str(title)[:120],
    }
    if subtitle:
        card["subtitle"] = str(subtitle)[:80]
    if badge:
        card["badge"] = str(badge)[:12]
    doc = {
        "updateComponents": {
            "root": "root",
            "components": [
                {"id": "root", "component": "Column", "children": ["c1"]},
                card,
            ],
        }
    }
    return _dumps(doc)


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
    return _dumps(doc)

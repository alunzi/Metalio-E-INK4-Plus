"""Checklist service backed by SQLite.

Device contract (firmware `checklist_service.cc`):
  GET    /api/checklist/items                 -> {"code":0,"data":[{id,title,planDate,planTime,status}]}
  POST   /api/checklist/items                 -> create (LLM tool / admin)
  POST   /api/checklist/items/{id}/complete   -> mark done
  DELETE /api/checklist/items/{id}            -> delete
Field limits: id <= 47 bytes, title <= 95 bytes, planDate/planTime/status <= 15 bytes, max 64 items.
"""
from __future__ import annotations

import re
from datetime import date, timedelta

from .db import connect, new_id, now_iso
from .timeutil import now_local

MAX_ITEMS = 64
MAX_ID_BYTES = 47
MAX_TITLE_BYTES = 95
MAX_FIELD_BYTES = 15

_DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
_TIME_RE = re.compile(r"^\d{2}:\d{2}$")


class ChecklistError(Exception):
    pass


def truncate_utf8(value: str, max_bytes: int) -> str:
    raw = value.encode("utf-8")
    if len(raw) <= max_bytes:
        return value
    return raw[:max_bytes].decode("utf-8", "ignore")


def today_str() -> str:
    return now_local().date().isoformat()


def normalize_date(value: str | None) -> str:
    raw = (value or "").strip()
    if not raw:
        return ""
    aliases = {"今天": 0, "明天": 1, "后天": 2, "大后天": 3, "昨天": -1}
    if raw in aliases:
        return (date.fromisoformat(today_str()) + timedelta(days=aliases[raw])).isoformat()
    raw = raw.replace("/", "-").replace(".", "-")
    match = re.match(r"^(\d{4})-(\d{1,2})-(\d{1,2})$", raw)
    if match:
        return f"{int(match.group(1)):04d}-{int(match.group(2)):02d}-{int(match.group(3)):02d}"
    return ""


_CN_DIGITS = {"零": 0, "一": 1, "二": 2, "两": 2, "三": 3, "四": 4, "五": 5, "六": 6, "七": 7, "八": 8, "九": 9}


def _cn_number(text: str) -> int | None:
    text = text.strip()
    if not text:
        return None
    if text.isdigit():
        return int(text)
    if "十" in text:
        left, _, right = text.partition("十")
        tens = _CN_DIGITS.get(left, 1) if left else 1
        ones = _CN_DIGITS.get(right, 0) if right else 0
        return tens * 10 + ones
    return _CN_DIGITS.get(text)


def normalize_time(value: str | None) -> str:
    raw = (value or "").strip().replace("：", ":")
    if not raw:
        return ""
    period = ""
    for prefix in ("上午", "早上", "清晨", "凌晨", "中午", "下午", "傍晚", "晚上", "夜里"):
        if raw.startswith(prefix):
            period = prefix
            raw = raw[len(prefix):]
            break
    raw = raw.replace("点钟", "点")
    half = raw.endswith("半")
    if half:
        raw = raw[:-1]
    raw = raw.rstrip("整分").replace("分", "")
    raw = raw.replace("点", ":").replace("时", ":")
    if raw.endswith(":"):
        raw += "30" if half else "00"
    elif half and ":" in raw:
        raw += "30"
    parts = raw.split(":")[:2]
    hour = _cn_number(parts[0])
    minute = _cn_number(parts[1]) if len(parts) > 1 and parts[1] else 0
    if hour is None or minute is None:
        return ""
    if period in ("下午", "傍晚", "晚上", "夜里") and hour < 12:
        hour += 12
    elif period == "中午" and hour < 11:
        hour += 12
    elif period in ("上午", "早上", "清晨", "凌晨") and hour == 12:
        hour = 0
    if not (0 <= hour <= 23 and 0 <= minute <= 59):
        return ""
    return f"{hour:02d}:{minute:02d}"


def _row_to_item(row) -> dict:
    return {
        "id": row["id"],
        "title": row["title"],
        "planDate": row["plan_date"],
        "planTime": row["plan_time"],
        "status": row["status"],
    }


def list_items() -> list[dict]:
    with connect() as con:
        rows = con.execute(
            "SELECT * FROM checklist ORDER BY CASE WHEN status='done' THEN 1 ELSE 0 END, "
            "plan_date='' , plan_date, plan_time='', plan_time, created_at"
        ).fetchall()
    return [_row_to_item(r) for r in rows]


def get_item(item_id: str) -> dict | None:
    with connect() as con:
        row = con.execute("SELECT * FROM checklist WHERE id=?", (item_id,)).fetchone()
    return _row_to_item(row) if row else None


def add_item(title: str, plan_date: str | None = "", plan_time: str | None = "", status: str = "pending") -> dict:
    title = truncate_utf8((title or "").strip(), MAX_TITLE_BYTES)
    if not title:
        raise ChecklistError("待办内容不能为空")
    plan_date = normalize_date(plan_date)
    plan_time = normalize_time(plan_time)
    if plan_time and not plan_date:
        plan_date = today_str()
    status = "done" if status == "done" else "pending"
    with connect() as con:
        count = con.execute("SELECT COUNT(*) AS c FROM checklist").fetchone()["c"]
        if count >= MAX_ITEMS:
            raise ChecklistError("待办数量已达上限")
        item_id = truncate_utf8(new_id("t"), MAX_ID_BYTES)
        ts = now_iso()
        con.execute(
            "INSERT INTO checklist(id, title, plan_date, plan_time, status, created_at, updated_at, completed_at) "
            "VALUES(?,?,?,?,?,?,?,?)",
            (item_id, title, plan_date, plan_time, status, ts, ts, ts if status == "done" else ""),
        )
    return get_item(item_id) or {}


def complete_item(item_id: str) -> bool:
    with connect() as con:
        cur = con.execute(
            "UPDATE checklist SET status='done', completed_at=?, updated_at=? WHERE id=?",
            (now_iso(), now_iso(), item_id),
        )
        return cur.rowcount > 0


def reopen_item(item_id: str) -> bool:
    with connect() as con:
        cur = con.execute(
            "UPDATE checklist SET status='pending', completed_at='', updated_at=? WHERE id=?",
            (now_iso(), item_id),
        )
        return cur.rowcount > 0


def delete_item(item_id: str) -> bool:
    with connect() as con:
        cur = con.execute("DELETE FROM checklist WHERE id=?", (item_id,))
        return cur.rowcount > 0


def find_items(keyword: str = "", *, status: str = "all") -> list[dict]:
    items = list_items()
    if status in ("pending", "done"):
        items = [i for i in items if i["status"] == status]
    keyword = (keyword or "").strip()
    if keyword:
        items = [i for i in items if keyword in i["title"]]
    return items

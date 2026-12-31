"""Built-in tools: checklist CRUD + terminal (device) file access + documents.

Terminal file access is generic: the device publishes files (recordings, notes,
screenshots, ...) under an open `kind` slug and the AI reads them through
`list_device_files` / `get_device_file`. Future terminal capabilities only need
to upload a new kind of file.
"""
from __future__ import annotations

import json
import re
import time

from . import checklist, devices, documents
from .config import get_settings
from .tool_registry import ToolContext, ToolRegistry, ToolSpec, schema


def _json(value) -> str:
    return json.dumps(value, ensure_ascii=False)


def _find_item(item_id: str, title: str):
    item_id = (item_id or "").strip()
    title = (title or "").strip()
    if item_id:
        item = checklist.get_item(item_id)
        if item:
            return item, None
    if title:
        matches = checklist.find_items(title)
        if len(matches) == 1:
            return matches[0], None
        if not matches:
            return None, f"没有找到标题包含「{title}」的待办"
        lines = "；".join(f"{m['id']} {m['title']}" for m in matches[:5])
        return None, f"找到多条匹配的待办，请用编号指定：{lines}"
    return None, "需要提供待办的编号 id 或标题"


async def _add_todo(ctx: ToolContext, args: dict) -> str:
    item = checklist.add_item(
        str(args.get("title", "")),
        str(args.get("plan_date", "") or ""),
        str(args.get("plan_time", "") or ""),
    )
    when = " ".join(x for x in (item["planDate"], item["planTime"]) if x)
    return _json({"ok": True, "item": item, "message": f"已添加待办：{item['title']}" + (f"（{when}）" if when else "")})


async def _list_todo(ctx: ToolContext, args: dict) -> str:
    status = str(args.get("status", "all") or "all")
    if status not in ("all", "pending", "done"):
        status = "all"
    items = checklist.find_items(str(args.get("keyword", "") or ""), status=status)
    return _json({"ok": True, "count": len(items), "items": items[:64]})


async def _complete_todo(ctx: ToolContext, args: dict) -> str:
    item, error = _find_item(str(args.get("id", "")), str(args.get("title", "")))
    if error:
        return _json({"ok": False, "message": error})
    if item["status"] == "done":
        return _json({"ok": True, "message": f"待办「{item['title']}」已经是完成状态"})
    checklist.complete_item(item["id"])
    updated = checklist.get_item(item["id"]) or item
    return _json({"ok": True, "message": f"已完成待办：{item['title']}", "item": updated})


async def _delete_todo(ctx: ToolContext, args: dict) -> str:
    item, error = _find_item(str(args.get("id", "")), str(args.get("title", "")))
    if error:
        return _json({"ok": False, "message": error})
    checklist.delete_item(item["id"])
    return _json({"ok": True, "message": f"已删除待办：{item['title']}"})


async def _list_device_files(ctx: ToolContext, args: dict) -> str:
    kind = str(args.get("kind", "") or "").strip() or None
    try:
        limit = int(args.get("limit", 10))
    except (TypeError, ValueError):
        limit = 10
    files = devices.list_files(device_id=ctx.device_id, kind=kind, limit=limit)
    items = [
        {
            "id": f["id"],
            "kind": f["kind"],
            "name": f["name"],
            "size": f["size"],
            "duration_ms": f["duration_ms"],
            "status": f["status"],
            "created_at": f["created_at"],
        }
        for f in files
    ]
    return _json({"ok": True, "count": len(items), "files": items})


async def _get_device_file(ctx: ToolContext, args: dict) -> str:
    file_id = str(args.get("id", "") or "").strip()
    file = devices.get_file(file_id, include_text=True) if file_id else None
    if not file or file["device_id"] != ctx.device_id:
        return _json({"ok": False, "message": "没有找到该设备文件"})
    text = (file.get("text") or "").strip()
    return _json(
        {
            "ok": True,
            "file": {
                "id": file["id"],
                "kind": file["kind"],
                "name": file["name"],
                "duration_ms": file["duration_ms"],
                "status": file["status"],
                "created_at": file["created_at"],
                "meta": file["meta"],
            },
            "text": text[:4000],
            "text_truncated": len(text) > 4000,
        }
    )


async def _list_documents(ctx: ToolContext, args: dict) -> str:
    source = str(args.get("source", "") or "").strip() or None
    docs = documents.list_documents(device_id=ctx.device_id, source=source, limit=10)
    return _json({"ok": True, "documents": docs})


async def _get_document(ctx: ToolContext, args: dict) -> str:
    doc_id = str(args.get("id", "") or "").strip()
    doc = documents.get_document(doc_id) if doc_id else None
    if not doc or (doc["device_id"] and doc["device_id"] != ctx.device_id):
        return _json({"ok": False, "message": "没有找到该文档"})
    text = documents.render_text(doc)
    return _json({"ok": True, "id": doc["id"], "source": doc["source"], "title": doc["title"], "text": text[:4000]})




# ------------------------------------------------------------------ 今日头条（NAS 新闻服务）

_NEWS_ID_RE = re.compile(r"^\d{8}-\d{3}$")
_news_cache: dict[str, object] = {"at": 0.0, "base": "", "data": None}


async def _fetch_news_index() -> dict:
    """Fetch today's news index (id/title/digest/category...), cached for 60s."""
    import httpx

    base = get_settings().news_api_base.rstrip("/")
    now = time.time()
    cached = _news_cache.get("data")
    if cached and _news_cache.get("base") == base and now - float(_news_cache.get("at", 0)) < 60:
        return cached  # type: ignore[return-value]
    async with httpx.AsyncClient(timeout=10.0) as client:
        response = await client.get(f"{base}/api/news/edition/today/index.json")
        response.raise_for_status()
        data = response.json()
    if not isinstance(data, dict) or not isinstance(data.get("items"), list):
        raise ValueError("invalid news index")
    _news_cache.update({"at": now, "base": base, "data": data})
    return data


def _news_terms(query: str, keywords: list[str] | None) -> list[str]:
    terms: list[str] = []
    for raw in [*(keywords or []), query]:
        for part in re.split(r"[\s,，、/|]+", str(raw or "")):
            part = part.strip().lower()
            if len(part) >= 2 and part not in terms:
                terms.append(part)
    return terms


def _news_score(item: dict, terms: list[str]) -> int:
    hay = f"{item.get('title', '')} {item.get('digest', '')} {item.get('source', '')} {item.get('category', '')}".lower()
    score = 0
    for term in terms:
        if term in hay:
            score += len(term) * 10
        else:
            # 较长词（如“美伊局势”）按 2 字片段补充命中，提高召回
            grams = {term[i:i + 2] for i in range(len(term) - 1) if len(term[i:i + 2]) == 2}
            hits = sum(1 for g in grams if g in hay)
            score += hits * 3
    return score


async def _search_news(ctx: ToolContext, args: dict) -> str:
    try:
        limit = max(1, min(8, int(args.get("limit", 5))))
    except (TypeError, ValueError):
        limit = 5
    query = str(args.get("query", "") or "").strip()
    keywords = args.get("keywords") if isinstance(args.get("keywords"), list) else []
    category = str(args.get("category", "") or "").strip()
    try:
        data = await _fetch_news_index()
    except Exception as exc:  # noqa: BLE001 - tool failures go back to the model
        return _json({"ok": False, "message": f"今日头条服务暂不可用：{exc}"})
    items = [it for it in data.get("items", []) if isinstance(it, dict)]
    if category:
        items = [it for it in items if str(it.get("category", "")) == category]
    terms = _news_terms(query, keywords)
    scored = [(it, _news_score(it, terms)) for it in items]
    matched = [it for it, score in sorted(scored, key=lambda x: -x[1]) if score > 0] if terms else []
    ranked = matched[:limit] if matched else items[:limit]
    out = [
        {
            "id": it.get("id", ""),
            "title": it.get("title", ""),
            "source": it.get("source", ""),
            "category": it.get("category", ""),
            "published_at": it.get("published_at", ""),
            "digest": str(it.get("digest", ""))[:180],
        }
        for it in ranked
    ]
    result = {
        "ok": True,
        "date": data.get("date", ""),
        "updated_at": data.get("updated_at", ""),
        "matched": len(matched),
        "items": out,
    }
    if terms and not matched:
        result["message"] = "今日新闻里没有找到匹配的报道，以下是今日最新新闻"
    return _json(result)


def _blocks_text(blocks: list | None) -> str:
    parts: list[str] = []
    for block in blocks or []:
        if not isinstance(block, dict):
            continue
        if block.get("type") == "li":
            items = [str(x).strip() for x in (block.get("items") or []) if str(x).strip()]
            if items:
                parts.append("；".join(items))
        elif block.get("text"):
            parts.append(str(block["text"]).strip())
    return "\n".join(p for p in parts if p)


async def _get_news_article(ctx: ToolContext, args: dict) -> str:
    article_id = str(args.get("id", "") or "").strip()
    if not _NEWS_ID_RE.match(article_id):
        return _json({"ok": False, "message": "文章编号格式不正确（如 20261231-001）"})
    import httpx

    base = get_settings().news_api_base.rstrip("/")
    try:
        async with httpx.AsyncClient(timeout=10.0) as client:
            response = await client.get(f"{base}/api/news/article/{article_id}.json")
        if response.status_code != 200:
            return _json({"ok": False, "message": "没有找到该文章"})
        article = response.json()
    except Exception as exc:  # noqa: BLE001
        return _json({"ok": False, "message": f"今日头条服务暂不可用：{exc}"})
    return _json(
        {
            "ok": True,
            "id": article.get("id", article_id),
            "title": article.get("title", ""),
            "source": article.get("source", ""),
            "category": article.get("category", ""),
            "published_at": article.get("published_at", ""),
            "text": _blocks_text(article.get("blocks"))[:2500] or str(article.get("digest", ""))[:1000],
        }
    )


def build_registry() -> ToolRegistry:
    registry = ToolRegistry()

    registry.register(
        ToolSpec(
            name="add_todo",
            description="新增一条待办事项。用户说“提醒我/记一下/待办”时调用。日期时间可由用户口语转成 YYYY-MM-DD 与 HH:MM。",
            parameters=schema(
                {
                    "title": {"type": "string", "description": "待办内容，尽量简短，不超过 40 个汉字"},
                    "plan_date": {"type": "string", "description": "计划日期 YYYY-MM-DD，省略表示不限日期"},
                    "plan_time": {"type": "string", "description": "计划时间 HH:MM，可省略"},
                },
                ["title"],
            ),
            handler=_add_todo,
            risk="write",
        )
    )
    registry.register(
        ToolSpec(
            name="list_todo",
            description="查询待办列表。用户问“我有哪些待办/今天要做什么”时调用。",
            parameters=schema(
                {
                    "status": {"type": "string", "enum": ["all", "pending", "done"], "description": "筛选状态，默认 pending"},
                    "keyword": {"type": "string", "description": "可选关键词过滤"},
                }
            ),
            handler=_list_todo,
            risk="read",
        )
    )
    registry.register(
        ToolSpec(
            name="complete_todo",
            description="把某条待办标记为已完成。优先用 list_todo 得到的 id；也可以传标题关键词。",
            parameters=schema(
                {
                    "id": {"type": "string", "description": "待办编号，如 t-xxxxxxxxxxxx"},
                    "title": {"type": "string", "description": "待办标题或其中的关键词（没有 id 时使用）"},
                }
            ),
            handler=_complete_todo,
            risk="write",
        )
    )
    registry.register(
        ToolSpec(
            name="delete_todo",
            description="删除某条待办。用户说“删掉待办”时调用。",
            parameters=schema(
                {
                    "id": {"type": "string", "description": "待办编号"},
                    "title": {"type": "string", "description": "待办标题关键词"},
                }
            ),
            handler=_delete_todo,
            risk="write",
        )
    )
    registry.register(
        ToolSpec(
            name="list_device_files",
            description="列出这台设备上的文件（录音、笔记、截图等）。用户问“我录的音/设备上的文件/刚才的录音”时调用。",
            parameters=schema(
                {
                    "kind": {"type": "string", "description": "文件类别，如 recording、note；省略为全部"},
                    "limit": {"type": "integer", "description": "最多返回条数，默认 10"},
                }
            ),
            handler=_list_device_files,
            risk="read",
        )
    )
    registry.register(
        ToolSpec(
            name="get_device_file",
            description="读取某个设备文件的详情与已转写的文字内容，用于回答关于录音/笔记内容的问题。",
            parameters=schema(
                {"id": {"type": "string", "description": "文件编号，来自 list_device_files"}},
                ["id"],
            ),
            handler=_get_device_file,
            risk="read",
        )
    )
    registry.register(
        ToolSpec(
            name="list_documents",
            description="列出这台设备相关的文档（会议纪要、转写全文等）。",
            parameters=schema(
                {"source": {"type": "string", "description": "文档类型：minutes / transcript / note；省略为全部"}}
            ),
            handler=_list_documents,
            risk="read",
        )
    )
    registry.register(
        ToolSpec(
            name="get_document",
            description="读取一份文档的正文，用于回答关于会议纪要内容的问题。",
            parameters=schema({"id": {"type": "string", "description": "文档编号"}}, ["id"]),
            handler=_get_document,
            risk="read",
        )
    )
    registry.register(
        ToolSpec(
            name="search_news",
            description=(
                "查询 NAS 今日头条的今日新闻（AI 已精排），用于回答时事、新闻、今天发生了什么、"
                "国际局势、财经科技动态等问题。用户问“现在/最近/今天…怎么样了”时先调用本工具；"
                "keywords 应尽量给出 2~4 个同义或相关关键词（如 美国、伊朗、美伊）。"
            ),
            parameters=schema(
                {
                    "query": {"type": "string", "description": "用户想查的主题或原问题"},
                    "keywords": {
                        "type": "array",
                        "items": {"type": "string"},
                        "description": "可选关键词列表，可包含简称、别名、人名、地名",
                    },
                    "category": {"type": "string", "description": "可选分类：要闻/国内/国际/财经/科技/体育/健康"},
                    "limit": {"type": "integer", "description": "返回条数，默认 5，最多 8"},
                }
            ),
            handler=_search_news,
            risk="read",
        )
    )
    registry.register(
        ToolSpec(
            name="get_news_article",
            description="读取一条今日头条文章的正文，用于回答关于某篇新闻细节的问题（id 来自 search_news）。",
            parameters=schema({"id": {"type": "string", "description": "文章编号，如 20261231-001"}}, ["id"]),
            handler=_get_news_article,
            risk="read",
        )
    )
    return registry


REGISTRY: ToolRegistry | None = None


def get_registry() -> ToolRegistry:
    global REGISTRY
    if REGISTRY is None:
        REGISTRY = build_registry()
    return REGISTRY

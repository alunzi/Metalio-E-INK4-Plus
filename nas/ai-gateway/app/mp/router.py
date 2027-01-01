"""公众号阅读 HTTP 路由（当前仅 M0 探测入口，需管理员令牌）。"""
from __future__ import annotations

import hmac

from fastapi import APIRouter, Request
from fastapi.responses import PlainTextResponse

from ..config import get_settings
from .probe import run_probe

router = APIRouter()


def _admin_ok(request: Request) -> bool:
    token = get_settings().weread_admin_token
    if not token:
        return False
    provided = request.headers.get("x-admin-token") or request.query_params.get("token") or ""
    return hmac.compare_digest(provided.encode(), token.encode())


@router.get("/api/mp/probe")
async def mp_probe(request: Request) -> PlainTextResponse:
    """浏览器打开即可运行的 M0 数据源探测（?token=<ADMIN_TOKEN>）。

    可选参数：mp=MP_WXS_xxx、pages=1..5、delay=0.5..5、keyword=..、skip_search=1。
    """
    if not _admin_ok(request):
        return PlainTextResponse("403 未授权：需要 ?token=<ADMIN_TOKEN> 或 X-Admin-Token 头\n", status_code=403)
    params = request.query_params
    try:
        pages = max(1, min(5, int(params.get("pages") or 1)))
    except ValueError:
        pages = 1
    try:
        delay = max(0.5, min(5.0, float(params.get("delay") or 2.0)))
    except ValueError:
        delay = 2.0
    lines = await run_probe(
        mp_id=(params.get("mp") or "").strip(),
        pages=pages,
        delay=delay,
        keyword=(params.get("keyword") or "中国新闻网").strip(),
        skip_search=params.get("skip_search") in ("1", "true", "yes"),
    )
    return PlainTextResponse("\n".join(lines) + "\n")

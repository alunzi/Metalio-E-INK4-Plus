"""WeRead 公众号（MP）数据解析：纯函数，便于离线测试。

真实响应结构（2027-01-01 实测，``/web/mp/articles?bookId=MP_WXS_xxx&offset=n``）::

    {"reviews": [
        {"createTime": 1798703111, "subCount": 6, "subReviews": [
            {"reviewId": "MP_WXS_xxx_WR...",
             "review": {"reviewId": "MP_WXS_xxx_WR...", "createTime": 1798703111,
                        "belongBookId": "MP_WXS_xxx",
                        "mpInfo": {"originalId": "WR...", "pic_url": "...", "title": "...",
                                   "mp_name": "...", "avatar": "...", "time": 1798703111,
                                   "readNum": 100000, "likeNum": 282, ...}}}
        ]}
     ], "clearAll": 0, "synckey": ...}

``reviews`` 是按群发时间分组的一页（通常 20 组、约 50 篇），``offset`` 是
**已跳过的分组数**（下一页 = offset + 本页组数）。同一组的 subReviews 是同一
时间群发出去的多篇文章。
"""
from __future__ import annotations

import re
from typing import Any

MP_PREFIX = "MP_WXS_"
_MP_ID_RE = re.compile(r"^MP_WXS_\d{4,24}$")
_REVIEW_ID_RE = re.compile(r"^MP_WXS_\d{4,24}_[A-Za-z0-9_-]{6,200}$")


class MPError(Exception):
    """公众号模块通用错误。"""


class MPSessionExpired(MPError):
    """微信读书未登录 / 登录失效（errcode -2010 / -2012）。"""


class MPRateLimited(MPError):
    """微信读书风控（errcode -2041），需要冷却后再试。"""

    def __init__(self, message: str = "微信读书风控冷却中，请稍后再试", retry_after: int = 0) -> None:
        super().__init__(message)
        self.retry_after = retry_after


class MPNotSubscribed(MPError):
    """该公众号未被微信读书收录（errcode -2042）。"""


def err_code(doc: Any) -> int:
    if not isinstance(doc, dict):
        return 0
    for key in ("errCode", "errcode", "errorCode", "error_code"):
        value = doc.get(key)
        if isinstance(value, (int, float)):
            return int(value)
    return 0


def check_mp_id(value: str) -> str:
    text = (value or "").strip()
    if not _MP_ID_RE.match(text):
        raise MPError("公众号 id 不合法")
    return text


def check_review_id(value: str) -> str:
    text = (value or "").strip()
    if not _REVIEW_ID_RE.match(text):
        raise MPError("文章 id 不合法")
    return text


def mp_id_from_review(review_id: str) -> str:
    parts = (review_id or "").split("_")
    if len(parts) >= 3 and parts[0] == "MP" and parts[1] == "WXS":
        return f"MP_WXS_{parts[2]}"
    return ""


def normalize_url(url: str) -> str:
    text = (url or "").strip()
    if text.startswith("//"):
        text = "https:" + text
    elif text.startswith("http://"):
        text = "https://" + text[len("http://"):]
    return text


def _int(value: Any, default: int = 0) -> int:
    try:
        return int(value)
    except (TypeError, ValueError):
        return default


def normalize_article(item: Any) -> dict | None:
    """把一个 subReview 节点整理成文章元数据；字段缺失则返回 None。"""
    if not isinstance(item, dict):
        return None
    review = item.get("review") if isinstance(item.get("review"), dict) else item
    review_id = str(item.get("reviewId") or review.get("reviewId") or "").strip()
    if not _REVIEW_ID_RE.match(review_id):
        return None
    info = review.get("mpInfo") if isinstance(review.get("mpInfo"), dict) else {}
    title = str(info.get("title") or "").strip()
    if not title:
        return None
    published_at = _int(info.get("time") or review.get("createTime") or 0)
    return {
        "id": review_id,
        "mp_id": str(review.get("belongBookId") or mp_id_from_review(review_id)),
        "mp_name": str(info.get("mp_name") or "").strip(),
        "title": title,
        "cover": normalize_url(str(info.get("pic_url") or "")),
        "avatar": normalize_url(str(info.get("avatar") or "")),
        "original_id": str(info.get("originalId") or ""),
        "published_at": published_at,
        "read_num": _int(info.get("readNum")),
        "like_num": _int(info.get("likeNum")),
    }


def parse_articles(doc: Any) -> tuple[list[dict], int]:
    """解析往期文章列表响应，返回 (文章列表, 本页分组数)。"""
    if not isinstance(doc, dict):
        return [], 0
    groups = doc.get("reviews")
    if not isinstance(groups, list):
        return [], 0
    out: list[dict] = []
    group_count = 0
    seen: set[str] = set()
    for group in groups:
        if not isinstance(group, dict):
            continue
        group_count += 1
        subs = group.get("subReviews")
        if not isinstance(subs, list):
            continue
        for sub in subs:
            art = normalize_article(sub)
            if art is None or art["id"] in seen:
                continue
            seen.add(art["id"])
            out.append(art)
    return out, group_count


def parse_cover(doc: Any) -> dict:
    """解析 /api/mp/cover 响应（最新一篇标题+封面）。"""
    if not isinstance(doc, dict):
        return {}
    return {
        "name": str(doc.get("name") or "").strip(),
        "title": str(doc.get("title") or "").strip(),
        "cover": normalize_url(str(doc.get("pic_url") or "")),
        "avatar": normalize_url(str(doc.get("avatar") or "")),
    }


def extract_content_html(doc: Any) -> str:
    """从 /web/mp/content 响应里取正文 HTML（字段名未公开，取最长字符串）。"""
    if isinstance(doc, str):
        return doc
    longest = ""
    stack: list[Any] = [doc]
    while stack:
        node = stack.pop()
        if isinstance(node, dict):
            stack.extend(node.values())
        elif isinstance(node, list):
            stack.extend(node)
        elif isinstance(node, str) and len(node) > len(longest):
            longest = node
    return longest


_OG_URL_RE = re.compile(r'<meta[^>]+property=["\']og:url["\'][^>]+content=["\']([^"\']+)["\']', re.I)


def extract_canonical_url(html_text: str) -> str:
    match = _OG_URL_RE.search(html_text or "")
    return match.group(1).replace("&amp;", "&") if match else ""

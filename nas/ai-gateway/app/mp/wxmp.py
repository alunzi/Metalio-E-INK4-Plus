"""微信公众平台（mp.weixin.qq.com）备用采集通道。

凭据来自登录公众号后台后的浏览器 Cookie + URL 中的 token（管理页粘贴保存）。
个人订阅号即可使用，但 `cgi-bin/appmsg` 频控很紧（ret 200013 "freq control"，
一般 1 小时左右恢复），因此定位为低频备用列表源与历史回补通道，不做高频轮询。

接口结构参考开源项目 we-mp-rss（rachelos）实测：
- 搜索公众号: /cgi-bin/searchbiz?action=search_biz&begin=0&count=5&query=..&token=..&lang=zh_CN&f=json&ajax=1
- 文章列表:   /cgi-bin/appmsg?action=list_ex&begin=<页*5>&count=5&fakeid=..&type=9&query=&token=..&lang=zh_CN&f=json&ajax=1
- 正文:       appmsg 返回的 link（mp.weixin.qq.com/s?__biz=..&mid=..&idx=..&sn=..）是公开页面，
              服务器端直接抓取即可（只有 /s/<短token> 短链形式才需要完整浏览器环境）。

文章 ID 约定：`wx-<fakeid>-<aid>`，与微信读书的 reviewId（MP_WXS_*）互相独立。
"""

from __future__ import annotations

from typing import Any

import httpx

from .protocol import MPError

_HOST = "https://mp.weixin.qq.com"
_UA = (
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/135.0.0.0 Safari/537.36"
)


class WxSessionExpired(MPError):
    """公众平台登录态失效（ret 200003），需在管理页重新粘贴 Cookie。"""


class WxFreqLimited(MPError):
    """公众平台接口频控（ret 200013），一般 1 小时左右自然恢复。"""


class WxMpClient:
    """持有 Cookie + token 的公众平台后台会话客户端。"""

    def __init__(self, cookie: str, token: str) -> None:
        self.cookie = cookie.strip()
        self.token = str(token).strip()
        self._headers = {
            "User-Agent": _UA,
            "Referer": f"{_HOST}/cgi-bin/frame?t=home&lang=zh_CN",
            "Cookie": self.cookie,
        }

    async def _get_json(self, path: str, params: dict[str, str]) -> dict[str, Any]:
        url = _HOST + path
        async with httpx.AsyncClient(timeout=httpx.Timeout(15.0), follow_redirects=True) as http:
            resp = await http.get(url, params=params, headers=self._headers)
        try:
            doc = resp.json()
        except Exception as exc:
            raise MPError(f"公众平台返回非 JSON（HTTP {resp.status_code}）") from exc
        if not isinstance(doc, dict):
            raise MPError("公众平台返回结构异常")
        base = doc.get("base_resp") or {}
        ret = int(base.get("ret") or 0)
        if ret == 0:
            return doc
        msg = str(base.get("err_msg") or ret)
        if ret == 200003:
            raise WxSessionExpired("公众平台登录失效（ret 200003），请在管理页重新粘贴 Cookie")
        if ret == 200013:
            raise WxFreqLimited("公众平台频控中（ret 200013），一般 1 小时左右恢复")
        raise MPError(f"公众平台接口异常 ret={ret} {msg}")

    async def search_biz(self, query: str, count: int = 5) -> list[dict[str, Any]]:
        doc = await self._get_json(
            "/cgi-bin/searchbiz",
            {
                "action": "search_biz",
                "begin": "0",
                "count": str(count),
                "query": query,
                "token": self.token,
                "lang": "zh_CN",
                "f": "json",
                "ajax": "1",
            },
        )
        return [p for p in (doc.get("list") or []) if isinstance(p, dict)]

    async def list_articles(self, fakeid: str, page: int = 0, count: int = 5) -> list[dict[str, Any]]:
        """第 page 页（每页 count 篇），按发布时间倒序。"""
        doc = await self._get_json(
            "/cgi-bin/appmsg",
            {
                "action": "list_ex",
                "begin": str(max(0, page) * count),
                "count": str(count),
                "fakeid": fakeid,
                "type": "9",
                "query": "",
                "token": self.token,
                "lang": "zh_CN",
                "f": "json",
                "ajax": "1",
            },
        )
        out: list[dict[str, Any]] = []
        for item in doc.get("app_msg_list") or []:
            if not isinstance(item, dict):
                continue
            aid = str(item.get("aid") or "")
            link = str(item.get("link") or "")
            if not aid or not link:
                continue
            out.append(
                {
                    "id": f"wx-{fakeid}-{aid}",
                    "title": str(item.get("title") or ""),
                    "link": link,
                    "cover": str(item.get("cover") or ""),
                    "digest": str(item.get("digest") or ""),
                    "published_at": int(item.get("create_time") or 0),
                }
            )
        return out

    async def fetch_article_html(self, url: str) -> str:
        """抓取文章公开页 HTML（s?__biz=.. 规范链接）。"""
        async with httpx.AsyncClient(timeout=httpx.Timeout(20.0), follow_redirects=True) as http:
            resp = await http.get(
                url,
                headers={
                    "User-Agent": _UA,
                    "Accept": "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8",
                    "Accept-Language": "zh-CN,zh;q=0.9",
                },
            )
        if resp.status_code != 200:
            return ""
        return resp.text

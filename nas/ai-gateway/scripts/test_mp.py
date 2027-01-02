"""离线测试公众号模块（不联网）：

    python scripts/test_mp.py

覆盖：响应解析（真实字段结构）、HTML → blocks 清洗、账号同步/去重/分页/截断、
列表查询、错误码映射。目录用临时目录，不碰真实数据。
"""
from __future__ import annotations

import asyncio
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from app.config import Settings  # noqa: E402
from app.mp import clean, protocol  # noqa: E402
from app.mp.service import MpService  # noqa: E402

MP_ID = "MP_WXS_2398089220"


def _review(seq: int, ts: int, title: str) -> dict:
    original = f"WR{seq:04d}ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefghijklmnopqrstuvwxyz"
    review_id = f"{MP_ID}_{original}"
    return {
        "reviewId": review_id,
        "review": {
            "reviewId": review_id,
            "createTime": ts,
            "belongBookId": MP_ID,
            "mpInfo": {
                "originalId": original,
                "pic_url": f"http://mmbiz.qpic.cn/mmbiz_jpg/cover{seq}.jpg",
                "title": title,
                "content": "",
                "mp_name": "中国新闻网",
                "avatar": "http://wx.qlogo.cn/mmhead/avatar/0",
                "time": ts,
                "readNum": 1000 + seq,
                "likeNum": seq,
            },
        },
    }


def _page(items: list[dict]) -> dict:
    """把文章按群发批次（每组 2 篇）包成 /web/mp/articles 响应。"""
    groups = []
    for i in range(0, len(items), 2):
        chunk = items[i : i + 2]
        groups.append(
            {
                "createTime": chunk[0]["review"]["createTime"],
                "subCount": len(chunk),
                "subReviews": chunk,
            }
        )
    return {"reviews": groups, "clearAll": 0, "synckey": 123456}


def test_protocol() -> None:
    doc = _page([_review(1, 1798703111, "标题一"), _review(2, 1798703111, "标题二"), _review(3, 1798703000, "标题三")])
    arts, groups = protocol.parse_articles(doc)
    assert groups == 2 and len(arts) == 3, (groups, len(arts))
    first = arts[0]
    assert first["id"].startswith(f"{MP_ID}_WR0001"), first["id"]
    assert first["mp_id"] == MP_ID
    assert first["title"] == "标题一"
    assert first["cover"] == "https://mmbiz.qpic.cn/mmbiz_jpg/cover1.jpg"
    assert first["avatar"] == "https://wx.qlogo.cn/mmhead/avatar/0"
    assert first["published_at"] == 1798703111
    assert protocol.mp_id_from_review(first["id"]) == MP_ID
    assert protocol.err_code({"errCode": -2041}) == -2041
    assert protocol.err_code({"errcode": -2012}) == -2012
    assert protocol.check_mp_id(MP_ID) == MP_ID
    try:
        protocol.check_mp_id("MP_WXS_abc")
        raise AssertionError("should reject")
    except protocol.MPError:
        pass
    cover = protocol.parse_cover({"avatar": "http://a/0", "name": "中国新闻网", "title": "t", "pic_url": "http://b/1"})
    assert cover["avatar"] == "https://a/0" and cover["cover"] == "https://b/1"
    html = '<meta property="og:url" content="https://mp.weixin.qq.com/s/abc">'
    assert protocol.extract_canonical_url(html) == "https://mp.weixin.qq.com/s/abc"
    print("ok protocol")


def test_clean() -> None:
    html = """
    <html><body>
      <style>.x{color:red}</style>
      <div id="js_content">
        <p>第一段<strong>加粗</strong>文字。</p>
        <section><p>第二段<br/>换行后</p></section>
        <h2>小标题</h2>
        <blockquote><p>引用一段话</p></blockquote>
        <ul><li>条目一</li><li>条目二 <span>补充</span></li></ul>
        <p><img data-src="https://mmbiz.qpic.cn/a.jpg" src="data:image/gif;base64,xx"></p>
        <img src="http://mmbiz.qpic.cn/b.png">
        <p><iframe class="video_iframe" data-src="https://v.qq.com/"></iframe></p>
        <p>最后一段</p>
      </div>
    </body></html>
    """
    blocks, images = clean.parse_article_html(html)
    types = [b["type"] for b in blocks]
    assert types == ["paragraph", "paragraph", "heading", "quote", "list", "image", "image", "paragraph"], types
    assert blocks[0]["text"] == "第一段加粗文字。"
    assert blocks[2]["text"] == "小标题"
    assert blocks[3]["text"] == "引用一段话"
    assert blocks[4]["items"] == ["条目一", "条目二 补充"]
    assert blocks[5]["image"]["url"] == "https://mmbiz.qpic.cn/a.jpg"
    assert blocks[6]["image"]["url"] == "https://mmbiz.qpic.cn/b.png"
    assert images == ["https://mmbiz.qpic.cn/a.jpg", "https://mmbiz.qpic.cn/b.png"]
    assert "color:red" not in json.dumps(blocks, ensure_ascii=False)
    # 没有 js_content 时整体解析
    blocks2, _ = clean.parse_article_html("<div><p>只有正文容器外</p><p>第二段</p></div>")
    assert [b["text"] for b in blocks2] == ["只有正文容器外", "第二段"]


def test_service_sync() -> None:
    tmp = Path(tempfile.mkdtemp(prefix="mp-test-"))
    settings = Settings(data_dir=tmp, mp_articles_per_account=12, mp_request_delay_ms=0, mp_prefetch_per_round=0, mp_prefetch_next=0)
    service = MpService(settings)

    pages = {
        0: _page([_review(i, 1798704000 - i * 60, f"新文章{i}") for i in range(1, 9)]),  # 8 篇 / 4 组
        4: _page([_review(i + 20, 1798703000 - i * 60, f"旧文章{i}") for i in range(1, 9)]),  # 8 篇 / 4 组
        8: {"reviews": [], "clearAll": 0},
    }
    calls: list[str] = []

    async def fake_get(path: str):
        calls.append(path)
        offset = int(path.rsplit("offset=", 1)[1])
        return pages.get(offset, {"reviews": []})

    service._get = fake_get  # type: ignore[method-assign]
    acc = {
        "mp_id": MP_ID,
        "name": "中国新闻网",
        "avatar": "",
        "enabled": True,
        "subscribed": True,
        "last_sync_at": 0,
        "last_error": "",
        "article_count": 0,
        "last_article_at": 0,
        "last_article_title": "",
    }
    service._state["accounts"][MP_ID] = acc

    async def run() -> None:
        await service._sync_account(acc)
        index = service._load_index(MP_ID)
        assert len(index["articles"]) == 12, len(index["articles"])  # 截断到 12
        assert index["articles"][0]["title"] == "新文章1"
        assert index["articles"][-1]["title"] == "旧文章4", index["articles"][-1]["title"]
        assert acc["article_count"] == 12
        assert acc["last_article_title"] == "新文章1"
        assert acc["name"] == "中国新闻网" and "avatar" in acc
        assert len(calls) == 2 and "offset=0" in calls[0] and "offset=4" in calls[1]

        # 第二次同步：首页无新文章 → 只发 1 个请求并且内容不变
        calls.clear()
        await service._sync_account(acc)
        assert len(calls) == 1, calls
        index2 = service._load_index(MP_ID)
        assert [a["title"] for a in index2["articles"]] == [a["title"] for a in index["articles"]]

        # 列表查询
        got = service.get_articles(MP_ID, limit=5)
        assert got["total"] == 12 and len(got["articles"]) == 5
        assert got["articles"][0]["title"] == "新文章1"
        assert got["articles"][0]["mp_id"] == MP_ID
        older = service.get_articles(MP_ID, before=got["articles"][2]["published_at"])
        assert all(a["published_at"] < got["articles"][2]["published_at"] for a in older["articles"])
        latest = service.latest(limit=3)
        assert len(latest["articles"]) == 3
        meta = service._find_article(index["articles"][1]["id"])
        assert meta["title"] == "新文章2"

        # 错误码映射
        for code, exc_type in ((-2012, protocol.MPSessionExpired), (-2010, protocol.MPSessionExpired), (-2041, protocol.MPRateLimited), (-2042, protocol.MPNotSubscribed)):
            try:
                service._raise_for(200, {"errCode": code})
                raise AssertionError("should raise")
            except exc_type:
                pass
        try:
            service._raise_for(500, None)
            raise AssertionError("should raise")
        except protocol.MPError:
            pass
        # HTTP 200 + HTML 验证页 → 按风控处理（走退避，不反复戳）
        try:
            service._raise_for(200, None, hint="html")
            raise AssertionError("should raise")
        except protocol.MPRateLimited:
            pass
        # 冷却中同步（只读状态，不请求）
        service._state["cooldown_until"] = 9999999999
        summary = await service.sync(manual=False)
        assert summary["error"] == "cooldown" and summary["synced"] == 0

    asyncio.run(run())
    print("ok service")


def test_prefetch() -> None:
    """预抓新文章（同步轮）+ 连读预取（点开后后台预取同号后续 2 篇）。"""
    tmp = Path(tempfile.mkdtemp(prefix="mp-test-pf-"))
    settings = Settings(data_dir=tmp, mp_articles_per_account=12, mp_request_delay_ms=0, mp_prefetch_per_round=2, mp_prefetch_next=2)
    service = MpService(settings)

    reviews = [_review(i, 1798704000 - i * 60, f"文章{i}") for i in range(1, 5)]  # 4 篇 / 2 组
    content_calls: list[str] = []

    def _content_doc(seq: int) -> dict:
        text = f"这是第{seq}篇文章的正文内容，" * 12
        return {"errCode": 0, "content": f'<div id="js_content"><p>{text}</p></div>'}

    async def fake_get(path: str):
        if "mp/articles" in path:
            offset = int(path.rsplit("offset=", 1)[1])
            return _page(reviews) if offset == 0 else {"reviews": [], "clearAll": 0}
        if "mp/content" in path:
            rid = path.rsplit("reviewId=", 1)[1]
            content_calls.append(rid)
            return _content_doc(int(rid.split("_WR")[1][:4]))
        raise AssertionError("unexpected path " + path)

    service._get = fake_get  # type: ignore[method-assign]

    async def fake_accounts():
        return [{"mp_id": MP_ID, "name": "中国新闻网", "subscribed": True, "enabled": True}]

    service.accounts = fake_accounts  # type: ignore[method-assign]
    service._state["accounts"][MP_ID] = {
        "mp_id": MP_ID,
        "name": "中国新闻网",
        "avatar": "",
        "enabled": True,
        "subscribed": True,
        "last_sync_at": 0,
        "last_error": "",
        "article_count": 0,
        "last_article_at": 0,
        "last_article_title": "",
    }

    async def run() -> None:
        summary = await service.sync(manual=False)
        assert summary["synced"] == 1 and summary["failed"] == 0, summary
        index = service._load_index(MP_ID)
        assert len(index["articles"]) == 4
        cdir = tmp / "mp" / "content"
        # 预抓新文章：上限 2，取最新 2 篇（文章1、文章2）
        assert len(content_calls) == 2, content_calls
        ids = {p.stem for p in cdir.glob("*.json")}
        assert index["articles"][0]["id"] in ids and index["articles"][1]["id"] in ids, ids

        # 连读预取：重抓第 2 篇后，后台应预取第 3、4 篇
        second = index["articles"][1]["id"]
        (cdir / f"{second}.json").unlink()
        before = len(content_calls)
        await service.get_content(second)
        for _ in range(50):
            await asyncio.sleep(0.01)
            if len(content_calls) >= before + 3:
                break
        assert len(content_calls) == before + 3, content_calls  # 重抓 1 次 + 后台预取 2 篇
        third, fourth = index["articles"][2]["id"], index["articles"][3]["id"]
        assert (cdir / f"{third}.json").exists() and (cdir / f"{fourth}.json").exists()

    asyncio.run(run())
    print("ok prefetch")


def test_cover_fallback() -> None:
    """列表接口 -2041（被限频/被新版废弃）时自动降级 /api/mp/cover 增量采集。"""
    tmp = Path(tempfile.mkdtemp(prefix="mp-test-cover-"))
    settings = Settings(data_dir=tmp, mp_articles_per_account=12, mp_request_delay_ms=0, mp_prefetch_per_round=0, mp_prefetch_next=0)
    service = MpService(settings)

    calls: list[str] = []
    cover_rid = f"{MP_ID}_WR9001ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefghijklmnopqrstuvwxyz"

    async def fake_get(path: str):
        calls.append(path.split("?")[0])
        if "mp/articles" in path:
            doc = {"errCode": -2041, "errMsg": "rate limited"}
        elif "api/mp/cover" in path:
            doc = {"name": "中国新闻网", "title": "封面文章1", "pic": "http://mmbiz.qpic.cn/c.jpg", "reviewId": cover_rid}
        else:
            raise AssertionError("unexpected path " + path)
        service._raise_for(200, doc)  # 模拟真实 _get 的错误码判定
        return doc

    service._get = fake_get  # type: ignore[method-assign]
    acc = {
        "mp_id": MP_ID,
        "name": "中国新闻网",
        "avatar": "",
        "enabled": True,
        "subscribed": True,
        "last_sync_at": 0,
        "last_error": "",
        "article_count": 0,
        "last_article_at": 0,
        "last_article_title": "",
    }
    service._state["accounts"][MP_ID] = acc

    async def run() -> None:
        saved = await service._sync_account(acc)
        assert len(saved) == 1 and saved[0][1] == cover_rid, saved
        index = service._load_index(MP_ID)
        assert [a["title"] for a in index["articles"]] == ["封面文章1"]
        assert acc["last_error"] == "" and acc["article_count"] == 1
        assert calls.count("/web/mp/articles") == 1 and calls.count("/api/mp/cover") == 1

        # 第二轮：列表仍失败、cover 无新文章 → 空增量、不报错
        calls.clear()
        saved2 = await service._sync_account(acc)
        assert saved2 == [], saved2
        assert calls == ["/web/mp/articles", "/api/mp/cover"], calls

        # cover 也被风控 → 抛出 MPRateLimited，交回 sync() 走全局退避
        async def fake_get_fail(path: str):
            calls.append(path.split("?")[0])
            doc = {"errCode": -2041, "errMsg": "rate limited"}
            service._raise_for(200, doc)
            return doc

        service._get = fake_get_fail  # type: ignore[method-assign]
        calls.clear()
        try:
            await service._sync_account(acc)
            raise AssertionError("should raise")
        except protocol.MPRateLimited:
            pass
        assert calls == ["/web/mp/articles", "/api/mp/cover"], calls

    asyncio.run(run())
    print("ok cover")


def test_wx_fallback() -> None:
    """列表+cover 全挂时降级公众平台通道；wx 文章正文走公开页、不碰微信读书。"""
    from app.mp.wxmp import WxFreqLimited

    tmp = Path(tempfile.mkdtemp(prefix="mp-test-wx-"))
    settings = Settings(
        data_dir=tmp,
        mp_articles_per_account=12,
        mp_request_delay_ms=0,
        mp_prefetch_per_round=0,
        mp_prefetch_next=0,
        mp_wx_cookie="c",
        mp_wx_token="1",
    )
    service = MpService(settings)

    calls: list[str] = []
    FAKEID = "MjM5ODA4OTIyMA=="

    class FakeWx:
        async def search_biz(self, query, count=5):
            calls.append("search")
            return [{"fakeid": FAKEID, "nickname": query}]

        async def list_articles(self, fakeid, page=0, count=5):
            calls.append(f"wxlist{page}")
            return [
                {"id": f"wx-{fakeid}-9001", "title": "微信文章A", "link": "https://mp.weixin.qq.com/s?__biz=x&mid=1&idx=1&sn=a", "cover": "", "digest": "", "published_at": 1798705000},
                {"id": f"wx-{fakeid}-9002", "title": "微信文章B", "link": "https://mp.weixin.qq.com/s?__biz=x&mid=1&idx=2&sn=b", "cover": "", "digest": "", "published_at": 1798704900},
            ]

        async def fetch_article_html(self, url):
            calls.append("wxfetch")
            return '<html><body><div id="js_content"><p>' + "公众平台通道正文内容测试，" * 10 + "</p></div></body></html>"

    fake = FakeWx()
    service._wx_client = lambda: fake  # type: ignore[method-assign]

    async def fake_weread_get(path: str):
        calls.append(path.split("?")[0])
        doc = {"errCode": -2041, "errMsg": "rate limited"}
        service._raise_for(200, doc)
        return doc

    service._get = fake_weread_get  # type: ignore[method-assign]
    acc = {
        "mp_id": MP_ID,
        "name": "中国新闻网",
        "avatar": "",
        "enabled": True,
        "subscribed": True,
        "last_sync_at": 0,
        "last_error": "",
        "article_count": 0,
        "last_article_at": 0,
        "last_article_title": "",
    }
    service._state["accounts"][MP_ID] = acc

    async def run() -> None:
        saved = await service._sync_account(acc)
        assert len(saved) == 2 and saved[0][1].startswith("wx-"), saved
        index = service._load_index(MP_ID)
        arts = index["articles"]
        assert arts[0]["title"] == "微信文章A" and arts[0]["link"].startswith("https://mp.weixin.qq.com/s?")
        assert calls.count("/web/mp/articles") == 1 and calls.count("/api/mp/cover") == 1 and "wxlist0" in calls

        # wx 正文：公开页抓取入库
        aid = arts[0]["id"]
        detail = await service.get_content(aid)
        assert detail["blocks"] and detail["blocks"][0]["type"] == "paragraph"
        assert detail["source_url"].startswith("https://mp.weixin.qq.com/s?")
        assert "wxfetch" in calls

        # 再读走缓存，零请求
        calls.clear()
        detail2 = await service.get_content(aid)
        assert detail2["blocks"] == detail["blocks"] and calls == []

        # wx 也被频控 → 兜底返回 None → MPRateLimited 透传 + 频控冷却记录
        class FreqWx(FakeWx):
            async def list_articles(self, fakeid, page=0, count=5):
                raise WxFreqLimited("freq")

        service._wx_client = lambda: FreqWx()  # type: ignore[method-assign]
        calls.clear()
        try:
            await service._sync_account(acc)
            raise AssertionError("should raise")
        except protocol.MPRateLimited:
            pass
        assert service._state["wx_freq_until"] > 0

    asyncio.run(run())
    print("ok wx")


if __name__ == "__main__":
    test_protocol()
    test_clean()
    test_service_sync()
    test_prefetch()
    test_cover_fallback()
    test_wx_fallback()
    print("ALL OK")

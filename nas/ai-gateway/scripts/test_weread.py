#!/usr/bin/env python3
"""Offline tests for the WeRead module (no network / no account required).

Run from nas/ai-gateway:  python scripts/test_weread.py
"""
from __future__ import annotations

import asyncio
import base64
import hashlib
import io
import json
import os
import sys
import tempfile
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
os.environ.setdefault("DATA_DIR", tempfile.mkdtemp(prefix="weread-test-"))

from app.weread import protocol  # noqa: E402
from app.weread.client import WeReadError, WeReadPaused, WeReadSessionExpired  # noqa: E402
from app.weread.epub import Chapter, EpubBook, ImageAsset, build_epub  # noqa: E402
from app.weread.service import WereadService  # noqa: E402
from app.weread.xhtml import sanitize_chapter, strip_missing_images, visible_text_bytes  # noqa: E402

CHECKS = 0
FAILURES = 0


def check(ok: bool, what: str) -> None:
    global CHECKS, FAILURES
    CHECKS += 1
    if not ok:
        FAILURES += 1
        print(f"FAIL {what}")


def _b64url_nopad(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).decode().rstrip("=")


def test_protocol() -> None:
    check(protocol.encode_id("573976") == "b2632d7058c218b269e80c0", "encode_id web vector 573976")
    check(protocol.encode_id("13") == "c51323901dc51ce410c121b", "encode_id web vector 13")
    check(protocol.encode_id("3300133181") == "6d832b40813ab9a86g01102d", "encode_id web vector multi-chunk")
    check(protocol.encode_id("abc") == "900427206616263900156d7", "encode_id web vector non-digit")
    query = (
        "b=4c3f1d2e9a7b6c5d4e3f2a1b0c9d8e7f&c=abcdef0123456789abcdef0123456789"
        "&ct=1760000000&pc=9f8e7d6c&prevChapter=false&ps=a1b2c3&r=12345678&sc=1&st=0"
    )
    check(protocol.sign_query(query) == "6859ac12", "sign_query reference vector")
    check(protocol.sign_query("") == "2a0a2a0a", "sign_query empty")
    check(protocol.url_encode("a b") == "a%20b", "url_encode space")
    check(protocol.url_encode("中") == "%E4%B8%AD", "url_encode utf8")

    scrambled = (
        "56ysMeeroCDPnnnmmK_kuIDmrrXnlKjkuo7pqozVS4Hop6ofoIHmraPnoahogKvsboTkuK3mlofmraPmlofl7mXlrrnjgIJIZWx5my"
        "wgV2orZWFkISAxMjM0NS4"
    ).encode()
    n = len(scrambled)
    tail_len = min(4, (n + 9) // 10)
    positions = protocol.swap_positions(n, scrambled[n - tail_len :])
    check(positions == [12, 62, 58, 84, 106, 39, 63, 99, 11, 46], "swap positions vector")
    check(protocol.swap_positions(5, b"") == [0, 2], "short block fixed pair")
    restored = protocol.reverse_swaps(scrambled)
    plain = protocol.b64url_decode(restored or b"")
    check(plain.decode("utf-8").startswith("第1章 这是一段用于验证解码正确性"), "reverse swaps + b64url")
    check(len(plain) > 30, "decoded length")

    # 正文载荷是标准 base64（含 + /），不能把 + / 当非法字符丢掉
    std_raw = bytes(range(250, 256)) * 3
    std_b64 = base64.b64encode(std_raw)
    check((b"+" in std_b64 or b"/" in std_b64) and protocol.b64url_decode(std_b64) == std_raw, "b64 standard alphabet")
    check(protocol.b64url_decode(base64.urlsafe_b64encode(std_raw)) == std_raw, "b64 urlsafe alphabet")

    payload = b"m" + b"hello chapter payload"
    shard = hashlib.md5(payload).hexdigest().encode() + payload
    check(protocol.validate_shard(shard), "validate shard ok")
    check(not protocol.validate_shard(b"0" * 32 + payload), "validate shard rejects bad md5")
    check(not protocol.validate_shard(b"short"), "validate shard rejects short")

    s0 = hashlib.md5(b"X" + scrambled).hexdigest().encode() + b"X" + scrambled
    # first body byte is skipped by the protocol before decode -> start payload with a control byte
    payload2 = b"\x00" + scrambled
    s0 = hashlib.md5(payload2).hexdigest().encode() + payload2
    decoded = protocol.decode_chapter_shards([s0])
    check(decoded is not None and decoded.decode("utf-8").startswith("第1章"), "decode_chapter_shards single")

    check(protocol.classify_primary_response(b'{"bookId":"123","x":1}') == "json_meta", "classify json meta")
    check(protocol.classify_primary_response(b'{"errcode":-2012}') == "session", "classify session")
    check(protocol.classify_primary_response(b'{"errcode":0}') == "json_error", "classify json error")
    check(protocol.classify_primary_response(b"PK\x03\x04rest") == "zip", "classify zip")
    check(protocol.classify_primary_response(shard) == "shard", "classify shard")
    check(protocol.classify_primary_response(b"\x01\x02") == "invalid", "classify invalid")

    url, ext = protocol.normalize_image_url("//res.weread.qq.com/x/cover.JPG?x=1")
    check(url == "https://res.weread.qq.com/x/cover.JPG?x=1" and ext == "jpg", "normalize image url")
    check(protocol.normalize_image_url("http://res.weread.qq.com/x/a.jpg") is None, "reject non-https image")
    check(protocol.normalize_image_url("https://res.weread.qq.com/x/a.gif") is None, "reject gif image")
    check(protocol.normalize_cover_url("https://cdn.weread.qq.com/cover/abc") == "https://cdn.weread.qq.com/cover/abc", "cover no ext")
    check(protocol.extract_psvts(b'xx "psvts":"abc_-12" yy') == "abc_-12", "extract psvts")

    body = json.loads(protocol.make_content_body("123", "456", "abc", now=1760000000))
    check(body["b"] == protocol.encode_id("123") and body["c"] == protocol.encode_id("456"), "content body ids")
    check(body["ct"] == 1760000000 and body["prevChapter"] == "false" and body["sc"] == 1, "content body fields")
    check(bool(body["s"]) and body["ps"] == "abc", "content body signature")


def test_xhtml() -> None:
    out, _ = sanitize_chapter(b'<p class="x" id="y">\xe4\xbd\xa0\xe5\xa5\xbd</p>', title="t", chapter_index=0, plain_text=False)
    check(b"<p>\xe4\xbd\xa0\xe5\xa5\xbd</p>" in out, "attributes stripped")
    check(b"class=" not in out and b"id=" not in out, "attribute text removed")
    out, _ = sanitize_chapter("<p>前</p><script>var a = \"<p>不该出现</p>\";</script><p>后</p>", title="t", chapter_index=0, plain_text=False)
    check(b"<p>\xe5\x89\x8d</p><p>\xe5\x90\x8e</p>" in out and b"var a" not in out, "script content dropped")
    check("不该出现".encode() not in out, "script inner tag dropped")
    out, _ = sanitize_chapter("<style>p { color: red }</style><p>正文</p>", title="t", chapter_index=0, plain_text=False)
    check(b"<p>\xe6\xad\xa3\xe6\x96\x87</p>" in out and b"color" not in out, "style dropped")
    out, _ = sanitize_chapter("<p>AT&amp;T</p>", title="t", chapter_index=0, plain_text=False)
    check(b"AT&amp;T" in out, "existing entity preserved")
    out, _ = sanitize_chapter("<p>AT&T</p>", title="t", chapter_index=0, plain_text=False)
    check(b"AT&amp;T" in out, "bare amp escaped")
    out, _ = sanitize_chapter("<p>上<br>下</p>", title="t", chapter_index=0, plain_text=False)
    check(b"<p>\xe4\xb8\x8a<br/>\xe4\xb8\x8b</p>" in out, "br self-closing")
    out, _ = sanitize_chapter("<p>a<!-- hidden -->b</p>", title="t", chapter_index=0, plain_text=False)
    check(b"<p>ab</p>" in out, "comments dropped")

    real = (
        '<?xml version="1.0" encoding="utf-8"?>\r\n<html xmlns="http://www.w3.org/1999/xhtml"><head><title></title>'
        '<link href="../Styles/x.css" rel="stylesheet" /></head><body>\r\n  <h1 class="frontCover" title="封面">'
        '<img alt="封面" src="https://res.weread.qq.com/wrepub/cover.jpg" data-w="428px" /></h1>\r\n</body></html>'
    )
    out, images = sanitize_chapter(real, title="封面", chapter_index=3, plain_text=False)
    check(b"<html" not in out.split(b"<body>")[1].split(b"</body>")[0], "document shell removed")
    check(b"<link" not in out and b"class=" not in out, "head/link/class gone")
    check(b'<img src="images/ch000003-0.jpg" alt="\xe5\xb0\x81\xe9\x9d\xa2"/>' in out, "img rewritten")
    check(len(images) == 1 and images[0]["url"].startswith("https://res.weread.qq.com/"), "image recorded")

    out, images = sanitize_chapter('<p><img src="http://a/b.jpg"/></p>', title="t", chapter_index=0, plain_text=False)
    check(b"<img" not in out and not images, "http image dropped")

    out, _ = sanitize_chapter("第一行\n第二行", title="t", chapter_index=0, plain_text=True)
    check(b"<p>\xe7\xac\xac\xe4\xb8\x80\xe8\xa1\x8c<br/>\xe7\xac\xac\xe4\xba\x8c\xe8\xa1\x8c</p>" in out, "plain text newline")

    stripped = strip_missing_images('<p>a</p><img src="images/ch000001-0.jpg"/><p>b</p>', {"images/ch000001-0.jpg"})
    check("ch000001-0.jpg" not in stripped and "<p>a</p>" in stripped, "strip missing images")
    check(visible_text_bytes("<p>文字</p>") > 0, "visible text bytes")


def test_epub() -> None:
    tmp = Path(tempfile.mkdtemp())
    out = tmp / "book.epub"
    book = EpubBook(
        book_id="b1",
        title="测试书 <卷>",
        author="作者A",
        chapters=[Chapter("第一章", b'<html xmlns="http://www.w3.org/1999/xhtml"><body><p>hi</p></body></html>')],
        images=[ImageAsset("images/ch000000-0.jpg", b"\xff\xd8\xff\xe0data", "image/jpeg")],
        cover_href="cover.jpg",
        cover_media_type="image/jpeg",
        cover_data=b"\xff\xd8\xff\xe0cover",
    )
    build_epub(book, out)
    check(out.is_file(), "epub written")
    with zipfile.ZipFile(out) as zf:
        names = zf.namelist()
        check(names[0] == "mimetype", "mimetype first")
        check(zf.getinfo("mimetype").compress_type == zipfile.ZIP_STORED, "stored compression")
        check(zf.read("mimetype") == b"application/epub+zip", "mimetype payload")
        opf = zf.read("OEBPS/content.opf").decode()
        check("dc:creator" in opf and "作者A" in opf, "creator in opf")
        check("测试书 &lt;卷&gt;" in opf, "title escaped")
        check("cover-image" in opf and "properties=\"cover-image\"" in opf, "cover manifest")
        check("OEBPS/ch000000.xhtml" in names and "OEBPS/images/ch000000-0.jpg" in names, "chapter & image")
        check("OEBPS/nav.xhtml" in names and "第一章" in zf.read("OEBPS/nav.xhtml").decode(), "nav title")
        check(zf.read("OEBPS/cover.jpg") == b"\xff\xd8\xff\xe0cover", "cover written")


class _FakeClient:
    def __init__(self) -> None:
        self.logged_in = True
        self.vid = "vid-123456"
        self._cookies = {"wr_vid": self.vid, "wr_skey": "skey"}
        self.saved = 0
        self.cleared = 0
        self.added: list[str] = []

    async def close(self) -> None:
        return None

    def save_session(self) -> None:
        self.saved += 1

    def clear_session(self) -> None:
        self.logged_in = False
        self.vid = ""
        self._cookies = {}
        self.cleared += 1

    async def sync_shelf(self):
        return [
            {"book_id": "b1", "title": "书一", "author": "作者", "cover": "", "read_update_time": 20},
            {"book_id": "b2", "title": "书二", "author": "", "cover": "", "read_update_time": 10},
        ]

    async def prepare_book(self, book_id, out_path, *, progress=None, **kwargs):
        out_path = Path(out_path)
        if progress:
            progress(0.5, "中间")
        if book_id == "fail":
            raise WeReadError("测试失败")
        if book_id == "expired":
            raise WeReadSessionExpired("登录失效")
        if book_id == "pausable":
            should_pause = kwargs.get("should_pause")
            for step in range(200):
                if should_pause and should_pause():
                    raise WeReadPaused("已暂停")
                await asyncio.sleep(0.01)
            raise WeReadError("pausable never resumed")
        out_path.write_bytes(b"PK\x03\x04fake-epub-" + book_id.encode())
        if progress:
            progress(1.0, "完成")
        return {"path": str(out_path), "size": out_path.stat().st_size, "sha256": "abc", "title": "书一", "author": "作者",
                "chapters": 2, "images": 1, "mode": "generated"}

    async def book_info(self, book_id):
        return {"book_id": book_id, "title": "详情书名", "author": "详情作者", "intro": "简介",
                "cover": "https://cdn.weread.qq.com/cover/b1.jpg"}

    async def fetch_cover(self, url):
        return b"\xff\xd8\xff\xe0cover", "jpg"

    async def store_search(self, keyword):
        return [
            {"book_id": "b1", "title": "书一", "author": "作者", "cover": "https://cdn.weread.qq.com/c.jpg", "intro": ""},
            {"book_id": "s2", "title": "搜索书", "author": "某人", "cover": "", "intro": ""},
        ]

    async def add_to_shelf(self, book_id):
        self.added.append(book_id)
        return {"book_id": book_id, "added": True}

    async def store_list(self, channel, max_index=0):
        return {
            "channel": channel,
            "books": [
                {"book_id": "b1", "title": "书一", "author": "作者"},
                {"book_id": "s3", "title": "榜单书", "author": "x"},
            ],
            "next_max_index": max_index + 2,
            "has_more": True,
            "total": 30,
        }


async def test_service() -> None:
    from app.config import Settings

    tmp = Path(tempfile.mkdtemp())
    settings = Settings(data_dir=tmp, weread_cache_max_mb=0, weread_cover_cache_max_mb=10, weread_chapter_delay_ms=0)
    svc = WereadService(settings)
    svc.client = _FakeClient()

    status = svc.status()
    check(status["logged_in"] and status["account"].startswith("vid-"), "service status logged in")

    shelf = await svc.get_shelf(refresh=True)
    check(len(shelf["books"]) == 2 and shelf["books"][0]["book_id"] == "b1", "shelf sync")
    check(not shelf["books"][0]["prepared"], "not prepared yet")
    cached = await svc.get_shelf(refresh=False)
    check(cached["books"][0]["title"] == "书一", "shelf cache")

    # prepare b1
    st = await svc.request_prepare("b1")
    check(st["state"] in ("queued", "preparing"), "prepare queued")
    for _ in range(50):
        st = svc.get_book_status("b1")
        if st["state"] in ("ready", "failed"):
            break
        await asyncio.sleep(0.02)
    check(st["state"] == "ready" and st["prepared"], "prepare ready")
    check(svc._book_path("b1").read_bytes() == b"PK\x03\x04fake-epub-b1", "prepared file content")
    shelf = await svc.get_shelf(refresh=False)
    check(shelf["books"][0]["prepared"] and shelf["books"][0]["file_size"] > 0, "shelf marks prepared")
    detail = await svc.get_detail("b1")
    check(detail["title"] == "详情书名" and detail["prepared"], "detail merged")

    # max cache 0: preparing b2 evicts b1 but keeps b2
    await svc.request_prepare("b2")
    for _ in range(50):
        st2 = svc.get_book_status("b2")
        if st2["state"] in ("ready", "failed"):
            break
        await asyncio.sleep(0.02)
    check(st2["state"] == "ready", "second prepare ready")
    check(svc._book_path("b2").is_file() and not svc._book_path("b1").is_file(), "lru evicts old book")
    check(svc.get_book_status("b1")["state"] == "idle", "evicted status idle")

    # failure path
    await svc.request_prepare("fail")
    for _ in range(50):
        stf = svc.get_book_status("fail")
        if stf["state"] in ("ready", "failed"):
            break
        await asyncio.sleep(0.02)
    check(stf["state"] == "failed" and "测试失败" in stf["message"], "prepare failure message")

    # pause / resume path
    await svc.request_prepare("pausable")
    for _ in range(30):
        if svc.get_book_status("pausable")["state"] == "preparing":
            break
        await asyncio.sleep(0.01)
    paused = svc.pause_book("pausable")
    check(paused["state"] in ("preparing", "paused"), "pause request accepted")
    for _ in range(60):
        stp = svc.get_book_status("pausable")
        if stp["state"] == "paused":
            break
        await asyncio.sleep(0.02)
    check(stp["state"] == "paused" and stp["message"] == "已暂停", "job paused at chapter boundary")
    check(not stp.get("pause_requested"), "pause flag cleared after pause")
    stp2 = await svc.request_prepare("pausable")
    check(stp2["state"] in ("queued", "preparing"), "prepare resumes paused job")
    paused_again = svc.pause_book("pausable")
    for _ in range(60):
        stp = svc.get_book_status("pausable")
        if stp["state"] == "paused":
            break
        await asyncio.sleep(0.02)
    check(stp["state"] == "paused", "job can pause again after resume")

    # store browsing (channels / list / search / in_shelf flag / ttl cache)
    channels = svc.store_channels()
    top = channels["channels"]
    check(len(top) >= 5 and top[0]["id"] == "all" and top[0]["short"] == "推荐", "store top channels")
    check(any(c["id"] == "100000" for c in channels["categories"]), "store category list")
    check(any(c["id"] == "rising" for c in channels["rankings"]), "store ranking list")
    sr = await svc.store_search("测试")
    check(len(sr["books"]) == 2 and sr["books"][0]["in_shelf"] and not sr["books"][1]["in_shelf"], "store search + in_shelf")
    check("search:测试" in svc._store_cache, "store search cached")
    sl = await svc.store_list("rising", 20)
    check(sl["channel"] == "rising" and sl["next_max_index"] == 22 and sl["has_more"], "store list paging")
    check(sl["books"][0]["in_shelf"] and not sl["books"][1]["in_shelf"], "store list in_shelf")
    sl_clamped = await svc.store_list("rising", 999)
    check(sl_clamped["next_max_index"] <= 482, "store list clamps max_index")
    hot = await svc.store_hot_words()
    check(len(hot["words"]) >= 6, "store hot words fallback")

    # add to shelf + mobile token
    added = await svc.add_to_shelf("newb")
    check(added["added"] and "newb" in svc.client.added, "add to shelf calls upstream")
    shelf_after = await svc.get_shelf(refresh=False)
    check(any(b["book_id"] == "newb" for b in shelf_after["books"]), "added book inserted into shelf cache")
    token = svc.issue_mobile_token()
    check(svc.mobile_token_valid(token), "mobile token valid")
    msearch = await svc.mobile_search(token, "测试")
    check(len(msearch["books"]) == 2, "mobile search works")
    madded = await svc.mobile_add_to_shelf(token, "mob1")
    check(madded["added"] and "mob1" in svc.client.added, "mobile add to shelf")
    check(not svc.mobile_token_valid("bad-token"), "bad mobile token rejected")

    # cover caching
    cover = await svc.ensure_cover("b1")
    check(cover.is_file() and cover.suffix == ".jpg", "cover cached")

    # expired path
    await svc.request_prepare("expired")
    for _ in range(50):
        ste = svc.get_book_status("expired")
        if ste["state"] in ("ready", "failed"):
            break
        await asyncio.sleep(0.02)
    check(ste["state"] == "failed" and "登录失效" in ste["message"], "session expired failure")
    check(not svc.logged_in(), "session cleared on expiry")

    await svc.stop()


async def test_router() -> None:
    import httpx
    from app.main import app

    transport = httpx.ASGITransport(app=app)
    async with httpx.AsyncClient(transport=transport, base_url="http://test") as client:
        r = await client.get("/api/weread/status")
        body = r.json()
        check(r.status_code == 200 and body["code"] == 0 and "logged_in" in body["data"], "router status")
        r = await client.get("/api/weread/shelf")
        check(r.status_code == 401 and r.json()["code"] == 401, "router shelf not logged in")
        r = await client.get("/api/weread/books/b1/status")
        check(r.status_code == 200 and r.json()["data"]["state"] == "idle", "router book status")
        r = await client.post("/api/weread/books/b1/pause")
        check(r.status_code == 200 and r.json()["data"]["state"] == "idle", "router book pause")
        r = await client.get("/weread")
        check(r.status_code == 200 and "微信读书" in r.text, "admin page")
        r = await client.delete("/api/weread/cache")
        check(r.status_code == 403, "admin token required")



async def test_client_mock() -> None:
    import httpx
    from app.weread.client import WeReadClient

    tmp = Path(tempfile.mkdtemp())
    c = WeReadClient(tmp / "session.json")
    scrambled = (
        "56ysMeeroCDPnnnmmK_kuIDmrrXnlKjkuo7pqozVS4Hop6ofoIHmraPnoahogKvsboTkuK3mlofmraPmlofl7mXlrrnjgIJIZWx5my"
        "wgV2orZWFkISAxMjM0NS4"
    ).encode()
    payload0 = b"\x00" + scrambled[:80]
    payload1 = scrambled[80:]
    shard0 = hashlib.md5(payload0).hexdigest().encode() + payload0
    shard1 = hashlib.md5(payload1).hexdigest().encode() + payload1
    calls = {"poll": 0, "reader": 0, "e0": 0}

    def handler(request: httpx.Request) -> httpx.Response:
        path = request.url.path
        if path == "/api/auth/getLoginUid":
            return httpx.Response(200, json={"uid": "uid123"})
        if path == "/api/auth/getLoginInfo":
            calls["poll"] += 1
            if calls["poll"] == 1:
                return httpx.Response(200, json={"succeed": False, "logicCode": "LOGIN_SCAN"})
            return httpx.Response(
                200,
                json={"succeed": True, "webLoginVid": "vid999", "accessToken": "tok999"},
                headers={"set-cookie": "wr_rt=rt999; Path=/; HttpOnly"},
            )
        if path == "/web/shelf/sync":
            assert "wr_vid=vid999" in request.headers.get("cookie", "")
            return httpx.Response(200, json={"errcode": 0, "books": [
                {"bookId": "b_text", "title": "文本书", "author": "作者甲", "cover": "", "readUpdateTime": 100},
                {"bookId": "b_zip", "title": "整本书", "author": "", "cover": "", "readUpdateTime": 50},
            ]})
        if path == "/web/book/info":
            bid = request.url.params.get("bookId")
            return httpx.Response(200, json={"bookId": bid, "title": f"书名-{bid}", "author": "作者甲", "intro": "简介", "cover": ""})
        if path == "/web/shelf/add":
            body = json.loads(request.content)
            assert request.method == "POST" and body["bookIds"] == ["b_add"]
            return httpx.Response(200, json={"errcode": 0, "data": 1})
        if path == "/web/bookListInCategory/100000":
            assert request.url.params.get("rank") == "0"
            return httpx.Response(200, json={"books": [{"bookInfo": {"bookId": "cat1", "title": "分类书", "author": "甲"}}],
                                             "totalCount": 1, "hasMore": 0})
        if path == "/web/bookListInCategory/rising":
            assert request.url.params.get("rank") == "1"
            return httpx.Response(200, json={"books": [{"bookInfo": {"bookId": "rank1", "title": "榜单书", "author": "乙"}}],
                                             "totalCount": 1, "hasMore": 0})
        if path == "/web/book/chapterInfos":
            body = json.loads(request.content)
            bid = body["bookIds"][0]
            return httpx.Response(200, json={"data": [{"bookId": bid, "updated": [
                {"chapterUid": 101 if bid == "b_text" else 201, "chapterIdx": 1, "title": "第一章", "wordCount": 100, "paid": 0}
            ]}]})
        if path.startswith("/web/reader/"):
            calls["reader"] += 1
            return httpx.Response(200, content=b'<html>..."psvts":"ps123" ...</html>')
        if path == "/web/book/chapter/e_0":
            calls["e0"] += 1
            body = json.loads(request.content)
            assert body["ps"] == "ps123" and body["s"] and body["sc"] == 1
            if body["c"] == protocol.encode_id("101"):
                return httpx.Response(200, json={"bookId": "b_text", "extra": True})
            return httpx.Response(200, content=b"PK\x03\x04whole-zip-data")
        if path == "/web/book/chapter/t_0":
            return httpx.Response(200, content=shard0)
        if path == "/web/book/chapter/t_1":
            return httpx.Response(200, content=shard1)
        if path in ("/web/book/chapter/e_1", "/web/book/chapter/e_3"):
            return httpx.Response(200, content=b"{}")
        return httpx.Response(404, json={"errcode": 404})

    c._client = httpx.AsyncClient(transport=httpx.MockTransport(handler))
    uid = await c.fetch_login_uid()
    check(uid == "uid123", "mock login uid")
    info = await c.poll_login(uid)
    check(not info["succeed"] and info["logicCode"] == "LOGIN_SCAN", "mock login waiting/scanned")
    info = await c.poll_login(uid)
    check(info["succeed"] and c.logged_in and c.vid == "vid999", "mock login confirmed")
    check(c._cookies.get("wr_rt") == "rt999", "mock login absorbed set-cookie")
    check((tmp / "session.json").is_file(), "mock session saved")

    books = await c.sync_shelf()
    check([b["book_id"] for b in books] == ["b_text", "b_zip"], "mock shelf sorted")
    check(books[0]["title"] == "文本书" and books[1]["read_update_time"] == 50, "mock shelf fields")
    added = await c.add_to_shelf("b_add")
    check(added["added"] and added["book_id"] == "b_add", "mock shelf add")
    cat = await c.store_list("100000", 0)
    check(cat["books"][0]["book_id"] == "cat1", "mock category list rank=0")
    rank = await c.store_list("rising", 0)
    check(rank["books"][0]["book_id"] == "rank1", "mock ranking list rank=1")
    toc = await c.fetch_toc("b_text")
    check(len(toc) == 1 and toc[0]["uid"] == "101" and toc[0]["title"] == "第一章", "mock toc")

    out = tmp / "text.epub"
    prog = []
    result = await c.prepare_book("b_text", out, embed_images=True, max_images=0, chapter_delay_ms=0,
                                  progress=lambda v, m: prog.append((v, m)))
    check(result["mode"] == "generated" and result["title"] == "书名-b_text", "mock prepare text result")
    check(out.is_file(), "mock prepare text epub exists")
    with zipfile.ZipFile(out) as zf:
        names = zf.namelist()
        check("OEBPS/ch000000.xhtml" in names, "mock epub has chapter")
        ch = zf.read("OEBPS/ch000000.xhtml").decode()
        check("第1章" in ch and "Hello, WeRead!" in ch, "mock chapter decoded text in epub")
        opf = zf.read("OEBPS/content.opf").decode()
        check("作者甲" in opf and "书名-b_text" in opf, "mock epub title author")
    check(calls["reader"] == 1 and calls["e0"] == 1 and prog and prog[-1][0] == 1.0, "mock request flow")

    out2 = tmp / "zip.epub"
    result2 = await c.prepare_book("b_zip", out2, embed_images=False, max_images=0, chapter_delay_ms=0)
    check(result2["mode"] == "whole_zip" and out2.read_bytes() == b"PK\x03\x04whole-zip-data", "mock prepare whole zip")
    await c.close()


async def test_resume() -> None:
    from app.weread.client import WeReadClient, WeReadError

    tmp = Path(tempfile.mkdtemp())
    toc = [{"uid": str(100 + i), "idx": i, "title": f"第{i + 1}章", "paid": False} for i in range(4)]

    class _ResumeClient(WeReadClient):
        def __init__(self, fail_at: int, calls: list[int]) -> None:
            super().__init__(tmp / "session.json")
            self._cookies = {"wr_vid": "vid-resume", "wr_skey": "skey"}
            self.fail_at = fail_at
            self.calls = calls

        async def book_info(self, book_id: str) -> dict:
            return {"book_id": book_id, "title": "断点书", "author": "作者", "cover": ""}

        async def fetch_toc(self, book_id: str) -> list[dict]:
            return toc

        async def fetch_chapter(self, book_id: str, chapter: dict, chapter_index: int) -> dict:
            self.calls.append(chapter_index)
            if chapter_index == self.fail_at:
                raise WeReadError("模拟中断")
            if chapter_index == 0:
                return {
                    "kind": "chapter",
                    "xhtml": b'<p>\xe6\xad\xa3\xe6\x96\x870</p><img src="images/ch000000-0.jpg"/>',
                    "images": [
                        {
                            "href": "images/ch000000-0.jpg",
                            "url": "https://res.weread.qq.com/x.jpg",
                            "ext": "jpg",
                        }
                    ],
                }
            return {"kind": "chapter", "xhtml": f"<p>正文{chapter_index}</p>".encode(), "images": []}

        async def _fetch_image(self, url: str, max_bytes: int = 4 * 1024 * 1024) -> bytes | None:
            return b"\xff\xd8\xff\xe0image"

        async def fetch_cover(self, url: str):
            return None

    resume_dir = tmp / "resume" / "b_resume"
    out = tmp / "book.epub"
    calls1: list[int] = []
    first = _ResumeClient(fail_at=2, calls=calls1)
    failed = False
    try:
        await first.prepare_book(
            "b_resume", out, embed_images=True, max_images=10, chapter_delay_ms=0, resume_dir=resume_dir
        )
    except WeReadError:
        failed = True
    check(failed and calls1 == [0, 1, 2], "resume first run interrupted at chapter 3")
    meta = json.loads((resume_dir / "checkpoint.json").read_text(encoding="utf-8"))
    check(meta.get("completed") == 2, "resume checkpoint saves completed prefix")
    check((resume_dir / "images" / "0000_0.jpg").is_file(), "resume checkpoint keeps image")

    calls2: list[int] = []
    msgs: list[str] = []
    second = _ResumeClient(fail_at=-1, calls=calls2)
    result = await second.prepare_book(
        "b_resume",
        out,
        embed_images=True,
        max_images=10,
        chapter_delay_ms=0,
        progress=lambda _v, m: msgs.append(m),
        resume_dir=resume_dir,
    )
    check(calls2 == [2, 3], "resume skips completed chapters")
    check(any("从第 3/4 章继续" in m for m in msgs), "resume reports continue progress")
    check(result["chapters"] == 4 and result["title"] == "断点书", "resume result metadata")
    with zipfile.ZipFile(out) as zf:
        names = zf.namelist()
        check("OEBPS/ch000000.xhtml" in names and "OEBPS/images/ch000000-0.jpg" in names, "resume epub keeps image")
        check("正文3" in zf.read("OEBPS/ch000003.xhtml").decode(), "resume epub has later chapters")

    # pause at chapter boundary keeps checkpoint
    pause_dir = tmp / "resume" / "b_pause"
    pause_out = tmp / "pause.epub"
    calls3: list[int] = []
    stopper = _ResumeClient(fail_at=-1, calls=calls3)
    stop_flag = {"value": False}

    def should_pause() -> bool:
        return stop_flag["value"]
    orig_fetch = stopper.fetch_chapter

    async def fetch_and_flag(book_id: str, chapter: dict, chapter_index: int) -> dict:
        out = await orig_fetch(book_id, chapter, chapter_index)
        stop_flag["value"] = True
        return out

    stopper.fetch_chapter = fetch_and_flag  # type: ignore[method-assign]
    paused = False
    try:
        await stopper.prepare_book(
            "b_pause", pause_out, embed_images=True, max_images=10, chapter_delay_ms=0,
            resume_dir=pause_dir, should_pause=should_pause,
        )
    except WeReadPaused:
        paused = True
    check(paused and calls3 == [0], "pause stops before second chapter")
    pause_meta = json.loads((pause_dir / "checkpoint.json").read_text(encoding="utf-8"))
    check(pause_meta.get("completed") == 1, "pause keeps completed checkpoint")
    calls4: list[int] = []
    resumed = _ResumeClient(fail_at=-1, calls=calls4)
    await resumed.prepare_book(
        "b_pause", pause_out, embed_images=True, max_images=10, chapter_delay_ms=0, resume_dir=pause_dir
    )
    check(calls4 == [1, 2, 3], "resume after pause skips completed chapter")


def main() -> int:
    test_protocol()
    test_xhtml()
    test_epub()
    asyncio.run(test_service())
    asyncio.run(test_resume())
    asyncio.run(test_client_mock())
    asyncio.run(test_router())
    print(f"weread tests: {CHECKS} checks, {FAILURES} failed")
    return 0 if FAILURES == 0 else 1


if __name__ == "__main__":
    sys.exit(main())

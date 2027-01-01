"""M0 探测：用网关现有微信读书登录态验证公众号数据源是否可用。

不注册任何路由、不改数据库，只发少量 GET 请求并把原始响应落到
``<DATA_DIR>/mp_probe/`` 方便事后分析。用法（在 NAS 的 nas/ai-gateway 目录）::

    docker compose exec gateway python -m app.mp.probe
    docker compose exec gateway python -m app.mp.probe --mp MP_WXS_2398089220 --pages 3
    docker compose exec gateway python -m app.mp.probe --keyword 中国新闻网 --skip-search

步骤：
1. 同步微读书架，列出 ``book_id`` 以 ``MP_WXS_`` 开头的公众号；
2. ``GET /web/mp/articles?bookId=<id>&offset=<n>`` 翻页测往期文章列表（主路径）；
3. ``GET /api/mp/cover?bookId=<id>`` 测最新一篇兜底接口；
4. 取一篇文章的 reviewId 调 ``GET /web/mp/content?reviewId=<id>`` 测正文；
5. 从正文 HTML 抽 1~2 张图，带 ``Referer: https://mp.weixin.qq.com/`` 下载测防盗链；
6. 顺带探测微读搜索是否返回公众号类型。
"""
from __future__ import annotations

import argparse
import asyncio
import json
import re
import time
from pathlib import Path
from typing import Any

import httpx

from ..config import get_settings
from ..weread import protocol
from ..weread.client import WeReadClient, WeReadError, WeReadSessionExpired

_MP_PREFIX = "MP_WXS_"
_MAX_DUMP_BYTES = 2 * 1024 * 1024
_IMG_RE = re.compile(
    r'<(?:img|source|image)[^>]+?(?:data-src|data-original|src)\s*=\s*["\']([^"\']+)["\']',
    re.I,
)
_IMG_SRCSET_RE = re.compile(r'data-srcset\s*=\s*["\']([^"\']+)["\']', re.I)


def _short(text: str, limit: int = 300) -> str:
    text = " ".join(str(text or "").split())
    return text if len(text) <= limit else text[:limit] + "…"


def _errcode(doc: Any) -> int:
    if not isinstance(doc, dict):
        return 0
    for key in ("errcode", "errCode", "errorCode", "error_code"):
        value = doc.get(key)
        if isinstance(value, (int, float)):
            return int(value)
    return 0


def _walk_dicts(node: Any, depth: int = 0, max_depth: int = 10):
    """深度优先遍历所有 dict（外层先于内层）。"""
    if depth > max_depth:
        return
    if isinstance(node, dict):
        yield node
        for value in node.values():
            yield from _walk_dicts(value, depth + 1, max_depth)
    elif isinstance(node, list):
        for value in node:
            yield from _walk_dicts(value, depth + 1, max_depth)


def _collect_reviews(doc: Any) -> list[dict]:
    """收集所有含 reviewId 的 dict；同一 reviewId 取字段最多的那层（通常是最外层）。"""
    found: dict[str, dict] = {}
    for node in _walk_dicts(doc):
        rid = ""
        for key in ("reviewId", "review_id", "articleId", "article_id"):
            value = node.get(key)
            if isinstance(value, str) and value.strip():
                rid = value.strip()
                break
        if not rid:
            continue
        prev = found.get(rid)
        if prev is None or len(node) > len(prev):
            found[rid] = node
    return list(found.values())


def _flatten(node: Any, prefix: str = "", out: dict[str, str] | None = None, depth: int = 0) -> dict[str, str]:
    """把嵌套 dict 展平成 ``路径=值``（标量截断），用于打印字段结构。"""
    if out is None:
        out = {}
    if depth > 4 or len(out) >= 60:
        return out
    if isinstance(node, dict):
        for key, value in node.items():
            path = f"{prefix}.{key}" if prefix else str(key)
            _flatten(value, path, out, depth + 1)
    elif isinstance(node, list):
        if node:
            _flatten(node[0], f"{prefix}[0]", out, depth + 1)
    else:
        text = str(node)
        out[prefix] = text if len(text) <= 120 else text[:120] + "…"
    return out


def _write_dump(dump_dir: Path, name: str, data: bytes) -> Path:
    dump_dir.mkdir(parents=True, exist_ok=True)
    path = dump_dir / name
    path.write_bytes(data[:_MAX_DUMP_BYTES])
    return path


class Probe:
    def __init__(self, client: WeReadClient, dump_dir: Path, delay: float) -> None:
        self.client = client
        self.dump_dir = dump_dir
        self.delay = max(0.0, delay)
        self.lines: list[str] = []
        self._last_at = 0.0

    def log(self, message: str) -> None:
        line = f"[{time.strftime('%H:%M:%S')}] {message}"
        self.lines.append(line)
        print(line, flush=True)

    async def _pace(self) -> None:
        wait = self.delay - (time.monotonic() - self._last_at)
        if wait > 0:
            await asyncio.sleep(wait)
        self._last_at = time.monotonic()

    async def get(self, path: str, *, auth: bool = True) -> tuple[int, bytes, Any]:
        await self._pace()
        resp = await self.client._auth_request("GET", path) if auth else await self.client._request("GET", path, auth=False)
        body = resp.content
        try:
            doc = json.loads(body.decode("utf-8", "ignore"))
        except Exception:
            doc = None
        return resp.status_code, body, doc

    # ------------------------------------------------------------------ steps
    async def shelf_accounts(self) -> list[dict]:
        books = await self.client.sync_shelf()
        accounts = [b for b in books if str(b.get("book_id", "")).startswith(_MP_PREFIX)]
        self.log(f"书架同步完成：共 {len(books)} 条，其中公众号 {len(accounts)} 个")
        for acc in accounts:
            self.log(f"  书架公众号：{acc.get('book_id')} | {acc.get('title')} | author={acc.get('author')}")
        if not accounts:
            self.log("书架里没有 MP_WXS_* 条目：请先在微信读书 App 里搜索并「加入书架」一个公众号，再重跑。")
        return accounts

    async def probe_articles(self, mp_id: str, pages: int) -> tuple[list[dict], str]:
        items: list[dict] = []
        seen: set[str] = set()
        review_id = ""
        for page in range(pages):
            offset = page * 20
            path = f"/web/mp/articles?bookId={protocol.url_encode(mp_id)}&offset={offset}"
            try:
                status, body, doc = await self.get(path)
            except WeReadSessionExpired as exc:
                self.log(f"  articles offset={offset}: 登录失效 —— {exc}")
                break
            except WeReadError as exc:
                self.log(f"  articles offset={offset}: 请求异常 —— {exc}")
                break
            code = _errcode(doc)
            dump = _write_dump(self.dump_dir, f"articles_{mp_id}_offset{offset}.json", body)
            reviews = _collect_reviews(doc)
            self.log(
                f"  articles offset={offset}: HTTP {status} errcode={code} "
                f"reviewId 数={len(reviews)}（原始落盘 {dump.name}，{len(body)}B）"
            )
            if doc is None:
                self.log(f"    响应不是 JSON，片段：{_short(body.decode('utf-8', 'ignore'), 240)}")
                break
            if code != 0:
                self.log(f"    errcode 非 0：{_short(json.dumps(doc, ensure_ascii=False), 300)}")
                break
            if not reviews:
                self.log(f"    未在响应里找到 reviewId，顶层键：{list(doc.keys()) if isinstance(doc, dict) else type(doc)}")
                self.log(f"    片段：{_short(json.dumps(doc, ensure_ascii=False), 400)}")
                break
            new_count = 0
            for item in reviews:
                rid = str(
                    item.get("reviewId") or item.get("review_id") or item.get("articleId") or ""
                ).strip()
                if not rid or rid in seen:
                    continue
                seen.add(rid)
                items.append(item)
                new_count += 1
                if not review_id:
                    review_id = rid
            if new_count == 0:
                self.log("    本页没有新文章，停止翻页")
                break
            if page == 0:
                structure = _flatten(reviews[0])
                self.log(f"    首条字段（{len(structure)} 个）：{list(structure.keys())}")
                for key, value in list(structure.items())[:28]:
                    self.log(f"      {key} = {value}")
        self.log(f"往期列表合计：{len(items)} 篇（每页最多 20）；reviewId 样例={review_id[:70] if review_id else '(无)'}")
        return items, review_id

    async def probe_cover(self, mp_id: str) -> None:
        path = f"/api/mp/cover?bookId={protocol.url_encode(mp_id)}"
        try:
            status, body, doc = await self.get(path)
        except (WeReadSessionExpired, WeReadError) as exc:
            self.log(f"  cover: 请求异常 —— {exc}")
            return
        dump = _write_dump(self.dump_dir, f"cover_{mp_id}.json", body)
        self.log(f"  cover: HTTP {status} errcode={_errcode(doc)} {len(body)}B（{dump.name}）")
        if isinstance(doc, dict):
            flat = _flatten(doc)
            for key, value in list(flat.items())[:20]:
                self.log(f"      {key} = {value}")
        else:
            self.log(f"    片段：{_short(body.decode('utf-8', 'ignore'), 300)}")

    async def probe_content(self, review_id: str) -> str:
        if not review_id:
            self.log("  没有 reviewId，跳过正文探测")
            return ""
        path = f"/web/mp/content?reviewId={protocol.url_encode(review_id)}"
        try:
            status, body, doc = await self.get(path)
        except (WeReadSessionExpired, WeReadError) as exc:
            self.log(f"  content: 请求异常 —— {exc}")
            return ""
        code = _errcode(doc)
        text = body.decode("utf-8", "ignore")
        html = ""
        longest = ""
        if doc is not None:
            stack: list[Any] = [doc]
            while stack:
                node = stack.pop()
                if isinstance(node, dict):
                    stack.extend(node.values())
                elif isinstance(node, list):
                    stack.extend(node)
                elif isinstance(node, str) and len(node) > len(longest):
                    longest = node
        if len(longest) >= 100:
            html = longest
        elif isinstance(doc, dict):
            for key in ("content", "html"):
                value = doc.get(key)
                if isinstance(value, str) and len(value) > len(html):
                    html = value
        if not html:
            html = text
        dump = _write_dump(self.dump_dir, f"content_{review_id[-24:]}.json", body)
        has_js = "js_content" in html
        has_rich = "rich_media_content" in html
        self.log(
            f"  content: HTTP {status} errcode={code} {len(body)}B 最长字符串={len(longest)}B "
            f"js_content={has_js} rich_media_content={has_rich}（{dump.name}）"
        )
        if isinstance(doc, dict):
            flat = _flatten(doc)
            self.log(f"    顶层键：{list(doc.keys())}；展平字段：{list(flat.keys())[:16]}")
        self.log(f"    片段：{_short(html, 300)}")
        return html

    async def probe_images(self, html: str) -> None:
        urls: list[str] = []
        for match in _IMG_RE.findall(html):
            url = match.strip()
            if not url or url.startswith("data:") or url in urls:
                continue
            urls.append(url)
        for match in _IMG_SRCSET_RE.findall(html):
            first = match.split(",")[0].strip().split(" ")[0]
            if first and not first.startswith("data:") and first not in urls:
                urls.append(first)
        if not urls:
            self.log("  图片：正文 HTML 里没抽到 img 地址")
            return
        self.log(f"  图片：抽到 {len(urls)} 张，示例 {_short(urls[0], 160)}")
        headers = {"User-Agent": protocol.USER_AGENT, "Referer": "https://mp.weixin.qq.com/"}
        async with httpx.AsyncClient(timeout=httpx.Timeout(20.0), follow_redirects=True, headers=headers) as http:
            for idx, url in enumerate(urls[:2]):
                try:
                    resp = await http.get(url)
                    ctype = resp.headers.get("content-type", "")
                    self.log(
                        f"    图{idx} 下载：HTTP {resp.status_code} {len(resp.content)}B "
                        f"{ctype} magic={resp.content[:4].hex()}"
                    )
                    if resp.status_code == 200 and resp.content:
                        _write_dump(self.dump_dir, f"image_{idx}{'.jpg' if 'jpeg' in ctype or resp.content[:2] == b'\xff\xd8' else '.bin'}", resp.content)
                except httpx.HTTPError as exc:
                    self.log(f"    图{idx} 下载异常：{exc.__class__.__name__}: {exc}")

    async def probe_search(self, keyword: str) -> None:
        for path in (
            f"/web/mp/search?keyword={protocol.url_encode(keyword)}",
            f"/web/search/global?keyword={protocol.url_encode(keyword)}",
        ):
            try:
                status, body, doc = await self.get(path)
            except (WeReadSessionExpired, WeReadError) as exc:
                self.log(f"  search {path.split('?')[0]}: 请求异常 —— {exc}")
                continue
            has_mp = _MP_PREFIX.encode() in body
            self.log(f"  search {path.split('?')[0]}: HTTP {status} errcode={_errcode(doc)} {len(body)}B 含 MP_WXS={has_mp}")
            if doc is not None:
                self.log(f"    片段：{_short(json.dumps(doc, ensure_ascii=False), 300)}")

    def save_report(self) -> Path | None:
        if not self.lines:
            return None
        self.dump_dir.mkdir(parents=True, exist_ok=True)
        path = self.dump_dir / f"report_{time.strftime('%Y%m%d_%H%M%S')}.txt"
        path.write_text("\n".join(self.lines) + "\n", encoding="utf-8")
        return path


async def run_probe(
    *,
    mp_id: str = "",
    pages: int = 3,
    delay: float = 2.0,
    keyword: str = "中国新闻网",
    skip_search: bool = False,
    dump_dir: str = "",
) -> list[str]:
    """跑一遍探测并返回日志行；原始响应落盘到 dump_dir（默认 DATA_DIR/mp_probe）。"""
    settings = get_settings()
    client = WeReadClient(settings.data_dir / "weread" / "session.json")
    probe = Probe(client, Path(dump_dir) if dump_dir else settings.data_dir / "mp_probe", delay)
    try:
        if not client.logged_in:
            probe.log("微信读书未登录：请先在网关管理页 /weread 扫码登录。")
            return probe.lines
        accounts = await probe.shelf_accounts()
        mp_ids = [mp_id] if mp_id else [str(a.get("book_id")) for a in accounts]
        if not mp_ids:
            return probe.lines
        for mid in mp_ids:
            probe.log(f"==== 探测公众号 {mid} ====")
            _, review_id = await probe.probe_articles(mid, pages)
            await probe.probe_cover(mid)
            html = await probe.probe_content(review_id)
            if html:
                probe.log(f"  正文 HTML 长度 {len(html)}（落盘在 {probe.dump_dir}）")
                await probe.probe_images(html)
            else:
                probe.log("  正文为空或未取到，跳过图片探测")
        if not skip_search:
            probe.log(f"==== 搜索探测 keyword={keyword} ====")
            await probe.probe_search(keyword)
        report = probe.save_report()
        if report:
            probe.log(f"报告已保存：{report}")
        return probe.lines
    except Exception as exc:  # 探测脚本不因单点异常中断，把原因带回去
        probe.log(f"探测异常：{type(exc).__name__}: {exc}")
        return probe.lines
    finally:
        await client.close()


def main() -> int:
    parser = argparse.ArgumentParser(description="M0 公众号数据源探测（复用微信读书登录态）")
    parser.add_argument("--mp", default="", help="指定公众号 bookId（如 MP_WXS_2398089220）；不传则用书架里全部公众号")
    parser.add_argument("--pages", type=int, default=3, help="往期列表最多翻几页（每页约 20 篇，默认 3）")
    parser.add_argument("--delay", type=float, default=2.0, help="每个请求的间隔秒数（默认 2.0，避免风控）")
    parser.add_argument("--keyword", default="中国新闻网", help="搜索探测关键词")
    parser.add_argument("--skip-search", action="store_true", help="跳过搜索探测")
    parser.add_argument("--dump-dir", default="", help="原始响应落盘目录（默认 <DATA_DIR>/mp_probe）")
    args = parser.parse_args()
    lines = asyncio.run(
        run_probe(
            mp_id=args.mp,
            pages=args.pages,
            delay=args.delay,
            keyword=args.keyword,
            skip_search=args.skip_search,
            dump_dir=args.dump_dir,
        )
    )
    return 0 if lines else 1


if __name__ == "__main__":
    raise SystemExit(main())

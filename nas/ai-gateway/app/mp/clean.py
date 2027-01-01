"""公众号正文 HTML 清洗：转成与今日头条一致的 blocks。

输出块类型：``paragraph`` / ``heading`` / ``list`` / ``quote`` / ``image``。
图片块形如 ``{"type": "image", "image": {"url": "...", "w": 0, "h": 0}}``，
w/h 由服务端下载处理后回填。
"""
from __future__ import annotations

import html
import re
from html.parser import HTMLParser
from typing import Any

_VOID_TAGS = {"img", "br", "hr", "meta", "link", "input", "source", "area", "base", "col", "embed", "param", "track", "wbr"}
_SKIP_TAGS = {
    "script", "style", "noscript", "template", "svg", "canvas", "iframe",
    "video", "audio", "mpvoice", "mpvideo", "qqmusic", "mp-miniprogram",
    "mp-common-profile", "mp-common-videosnap", "mp-common-mpaudio",
}
_BLOCK_TAGS = {
    "p", "div", "section", "article", "header", "footer", "main", "aside",
    "pre", "figure", "figcaption", "table", "tr", "td", "th", "dl", "dt", "dd",
}
_HEADING_TAGS = {"h1", "h2", "h3", "h4", "h5", "h6"}
_LIST_TAGS = {"ul", "ol", "li"}
_WS_RE = re.compile(r"[ \t\r\f\v\u00a0\u3000]+")
_CTRL_RE = re.compile(r"[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]")
_IMG_ATTRS = ("data-src", "data-original", "data-lazy-src", "data-actualsrc", "data-url", "src")


def _pick_image_url(attrs: dict[str, str]) -> str:
    for key in _IMG_ATTRS:
        value = (attrs.get(key) or "").strip()
        if value and not value.lower().startswith("data:"):
            url = html.unescape(value)
            if url.startswith("//"):
                url = "https:" + url
            elif url.startswith("http://"):
                url = "https://" + url[len("http://"):]
            return url
    srcset = (attrs.get("srcset") or attrs.get("data-srcset") or "").strip()
    if srcset:
        first = srcset.split(",")[0].strip().split(" ")[0]
        if first and not first.lower().startswith("data:"):
            return first
    return ""


class _ContentParser(HTMLParser):
    def __init__(self, require_content: bool) -> None:
        super().__init__(convert_charrefs=True)
        self.require_content = require_content
        self.blocks: list[dict] = []
        self.images: list[str] = []
        self._buf: list[str] = []
        self._list_stack: list[list[str]] = []
        self._quote_depth = 0
        self._skip_depth = 0
        self._depth = 0
        self._content_depth: int | None = None
        self.found_content = False

    # -- state -------------------------------------------------------------
    @property
    def _inside(self) -> bool:
        return (not self.require_content) or (self._content_depth is not None)

    def _text(self) -> str:
        raw = "".join(self._buf)
        self._buf.clear()
        raw = _CTRL_RE.sub("", raw).replace("\r", "")
        raw = raw.replace("\n", " ")
        # 保留段落内换行以免中英文粘连：直接按空白压缩
        return _WS_RE.sub(" ", raw).strip()

    def _flush(self, btype: str = "paragraph") -> None:
        text = self._text()
        if not text:
            return
        if self._list_stack:
            self._list_stack[-1].append(text)
            return
        if self._quote_depth > 0:
            btype = "quote"
        if btype == "paragraph" and text == "[视频]":
            pass
        self.blocks.append({"type": btype, "text": text})

    def _add_image(self, url: str) -> None:
        if not url:
            return
        if url in self.images and url.startswith("data:"):
            return
        self._flush()
        self.images.append(url)
        self.blocks.append({"type": "image", "image": {"url": url, "w": 0, "h": 0}})

    # -- HTMLParser hooks --------------------------------------------------
    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        tag = tag.lower()
        if tag in _VOID_TAGS:
            self._void(tag, attrs)
            return
        self._depth += 1
        if self._skip_depth:
            if tag in _SKIP_TAGS:
                self._skip_depth += 1
            return
        if tag in _SKIP_TAGS:
            self._skip_depth = 1
            return
        attr_map = {k.lower(): (v or "") for k, v in attrs}
        if self._content_depth is None and attr_map.get("id") == "js_content":
            self.found_content = True
            self._content_depth = self._depth
        if not self._inside:
            return
        if tag in ("ul", "ol"):
            self._flush()
            self._list_stack.append([])
        elif tag == "li":
            self._flush()
        elif tag in _HEADING_TAGS:
            self._flush()
        elif tag == "blockquote":
            self._flush()
            self._quote_depth += 1
        elif tag in _BLOCK_TAGS:
            self._flush()

    def _void(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        if not self._inside or self._skip_depth:
            return
        if tag == "br":
            self._buf.append(" ")
            return
        if tag == "img":
            attr_map = {k.lower(): (v or "") for k, v in attrs}
            url = _pick_image_url(attr_map)
            self._add_image(url)

    def handle_startendtag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        tag = tag.lower()
        if tag in _VOID_TAGS:
            self._void(tag, attrs)
            return
        self.handle_starttag(tag, attrs)
        self.handle_endtag(tag)

    def handle_endtag(self, tag: str) -> None:
        tag = tag.lower()
        if tag in _VOID_TAGS:
            return
        if self._skip_depth:
            if tag in _SKIP_TAGS:
                self._skip_depth -= 1
            self._depth = max(0, self._depth - 1)
            return
        closing_content = self._content_depth is not None and self._depth == self._content_depth
        if self._inside:
            if tag == "li":
                item = self._text()
                if item and self._list_stack:
                    self._list_stack[-1].append(item)
            elif tag in ("ul", "ol"):
                items = self._list_stack.pop() if self._list_stack else []
                items = [it for it in items if it]
                if items:
                    self.blocks.append({"type": "list", "items": items})
            elif tag in _HEADING_TAGS:
                self._flush("heading")
            elif tag == "blockquote":
                self._flush("quote")
                self._quote_depth = max(0, self._quote_depth - 1)
            elif tag in _BLOCK_TAGS:
                self._flush()
        if closing_content:
            self._depth = max(0, self._depth - 1)
            self._content_depth = None
            return
        self._depth = max(0, self._depth - 1)

    def handle_data(self, data: str) -> None:
        if not data or not self._inside or self._skip_depth:
            return
        # 跳过纯空白（避免给行内标签加空格）
        if not data.strip():
            return
        self._buf.append(data)

    def finish(self) -> None:
        self._flush()
        while self._list_stack:
            items = [it for it in self._list_stack.pop() if it]
            if items:
                self.blocks.append({"type": "list", "items": items})


def _merge_blocks(blocks: list[dict]) -> list[dict]:
    """去掉空块与连续重复图片；相邻纯文字段落保持独立（保留原文分段）。"""
    out: list[dict] = []
    last_image = ""
    for block in blocks:
        btype = block.get("type")
        if btype == "image":
            url = str((block.get("image") or {}).get("url") or "")
            if not url or url == last_image:
                continue
            last_image = url
            out.append(block)
        elif btype == "list":
            items = [str(it).strip() for it in (block.get("items") or []) if str(it).strip()]
            if items:
                out.append({"type": "list", "items": items})
            last_image = ""
        else:
            text = str(block.get("text") or "").strip()
            if text:
                out.append({"type": btype or "paragraph", "text": text})
                last_image = ""
    return out


def parse_article_html(raw: str) -> tuple[list[dict], list[str]]:
    """解析公众号正文 HTML，返回 (blocks, 图片 URL 列表)。"""
    text = raw or ""
    require = "js_content" in text
    parser = _ContentParser(require)
    try:
        parser.feed(text)
        parser.close()
        parser.finish()
    except Exception:
        pass
    if require and not parser.found_content:
        parser = _ContentParser(False)
        try:
            parser.feed(text)
            parser.close()
            parser.finish()
        except Exception:
            pass
    return _merge_blocks(parser.blocks), list(dict.fromkeys(parser.images))


def blocks_to_text(blocks: list[dict], limit: int = 240) -> str:
    """取前几段纯文字摘要（用于列表摘要/测试）。"""
    parts: list[str] = []
    for block in blocks:
        if block.get("type") == "image":
            continue
        if block.get("type") == "list":
            parts.extend(block.get("items") or [])
        else:
            parts.append(str(block.get("text") or ""))
        if sum(len(p) for p in parts) >= limit:
            break
    return " ".join(parts)[:limit]

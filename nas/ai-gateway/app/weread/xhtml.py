"""Chapter HTML sanitizer for the generated EPUB.

Chapters returned by WeRead are server-rendered XHTML fragments.  The reader
engine only needs a small, well-formed subset, so tags are whitelisted,
attributes dropped (except image src/alt), script/style/head and footnote
annotations removed, and bare text/entities escaped.  Images are rewritten to
in-book paths and recorded for later download.
"""
from __future__ import annotations

import html
import html.entities
import re
from html.parser import HTMLParser
from typing import Any

from .protocol import normalize_image_url

ALLOWED_TAGS = {
    "p", "div", "section", "article",
    "h1", "h2", "h3", "h4", "h5", "h6",
    "blockquote", "ul", "ol", "li",
    "strong", "b", "em", "i", "br", "hr", "span", "img",
}
VOID_TAGS = {"br", "hr", "img"}

_ANNOTATION_CLASSES = {
    "duokan-footnote", "duokan-footnote-content", "duokan-footnote-item",
}
_ANNOTATION_ATTRS = {
    "epub:type": {"noteref", "footnote", "endnote", "rearnote"},
    "type": {"noteref", "footnote", "endnote", "rearnote"},
    "role": {"doc-noteref", "doc-footnote", "doc-endnote", "doc-rearnote"},
}
_CTRL_RE = re.compile(r"[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]")


def _xml_escape_text(text: str) -> str:
    return text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def _xml_escape_attr(text: str) -> str:
    return _xml_escape_text(text).replace('"', "&quot;")


def _is_annotation(attrs: list[tuple[str, str | None]]) -> bool:
    for name, value in attrs:
        if value is None:
            continue
        name = name.lower()
        tokens = {tok.strip().lower() for tok in value.split()}
        if name == "class" and tokens & _ANNOTATION_CLASSES:
            return True
        if name in _ANNOTATION_ATTRS and tokens & _ANNOTATION_ATTRS[name]:
            return True
    return False


class _Sanitizer(HTMLParser):
    def __init__(self, chapter_index: int, plain_text: bool) -> None:
        super().__init__(convert_charrefs=False)
        self.chapter_index = chapter_index
        self.plain_text = plain_text
        self.out: list[str] = []
        self.images: list[dict[str, Any]] = []
        self.skip_tag: str | None = None
        self.skip_depth = 0
        self.in_head = False

    # -- helpers ---------------------------------------------------------
    def _emit_text(self, data: str) -> None:
        if not data:
            return
        data = _CTRL_RE.sub("", data)
        if not data:
            return
        if self.plain_text:
            data = data.replace("\r", "")
            self.out.append(_xml_escape_text(data).replace("\n", "<br/>"))
        else:
            self.out.append(_xml_escape_text(data))

    def _handle_img(self, attrs: list[tuple[str, str | None]]) -> None:
        attr_map = {name.lower(): (value or "") for name, value in attrs}
        src = attr_map.get("src", "")
        alt = html.unescape(attr_map.get("alt", ""))
        normalized = normalize_image_url(src)
        if normalized is None:
            if alt:
                self.out.append(_xml_escape_text(alt))
            return
        url, ext = normalized
        href = f"images/ch{self.chapter_index:06d}-{len(self.images)}.{ext}"
        self.images.append({"url": url, "href": href, "ext": ext})
        self.out.append(f'<img src="{href}"')
        if alt:
            self.out.append(f' alt="{_xml_escape_attr(alt)}"')
        self.out.append("/>")

    def _start(self, tag: str, attrs: list[tuple[str, str | None]], self_closing: bool) -> None:
        tag = tag.lower()
        if self.skip_tag:
            if tag == self.skip_tag and not self_closing:
                self.skip_depth += 1
            return
        if tag == "head":
            if not self_closing:
                self.in_head = True
            return
        if self.in_head:
            return
        if tag in ("script", "style"):
            if not self_closing:
                self.skip_tag = tag
                self.skip_depth = 1
            return
        if _is_annotation(attrs):
            if not self_closing:
                self.skip_tag = tag
                self.skip_depth = 1
            return
        if tag == "img":
            self._handle_img(attrs)
            return
        if tag in ("html", "body"):
            return
        if tag not in ALLOWED_TAGS:
            return
        if tag in VOID_TAGS or self_closing:
            self.out.append(f"<{tag}/>")
        else:
            self.out.append(f"<{tag}>")

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        self._start(tag, attrs, self_closing=False)

    def handle_startendtag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        self._start(tag, attrs, self_closing=True)

    def handle_endtag(self, tag: str) -> None:
        tag = tag.lower()
        if self.skip_tag:
            if tag == self.skip_tag:
                self.skip_depth -= 1
                if self.skip_depth <= 0:
                    self.skip_tag = None
                    self.skip_depth = 0
            return
        if tag == "head":
            self.in_head = False
            return
        if self.in_head:
            return
        if tag in ALLOWED_TAGS and tag not in VOID_TAGS:
            self.out.append(f"</{tag}>")

    def handle_data(self, data: str) -> None:
        if self.skip_tag or self.in_head:
            return
        self._emit_text(data)

    def handle_entityref(self, name: str) -> None:
        if self.skip_tag or self.in_head:
            return
        if f"{name};" in html.entities.html5:
            self.out.append(f"&{name};")
        else:
            # Not a known HTML entity (HTMLParser accepts bare &name): keep as plain text.
            self.out.append("&amp;" + _xml_escape_text(name))

    def handle_charref(self, name: str) -> None:
        if self.skip_tag or self.in_head:
            return
        self.out.append(f"&#{name};")

    def handle_comment(self, data: str) -> None:
        return

    def handle_decl(self, decl: str) -> None:
        return

    def handle_pi(self, data: str) -> None:
        return

    def unknown_decl(self, data: str) -> None:
        return


def sanitize_chapter(
    raw: bytes | str,
    *,
    title: str,
    chapter_index: int,
    plain_text: bool,
) -> tuple[bytes, list[dict[str, Any]]]:
    """Return (complete XHTML document bytes, image descriptors)."""
    text = raw.decode("utf-8", "replace") if isinstance(raw, (bytes, bytearray)) else str(raw)
    text = text.lstrip("\ufeff")
    parser = _Sanitizer(chapter_index, plain_text)
    try:
        parser.feed(text)
        parser.close()
    except Exception:
        # Malformed input: fall back to visible text wrapped in paragraphs.
        plain = re.sub(r"<[^>]+>", " ", text)
        plain = html.unescape(plain)
        body = "<p>" + _xml_escape_text(plain).replace("\n", "<br/>") + "</p>"
        parser.out = [body]
        parser.images = []
    body = "".join(parser.out)
    if plain_text and body:
        body = f"<p>{body}</p>"
    doc = (
        '<?xml version="1.0" encoding="UTF-8"?>'
        '<html xmlns="http://www.w3.org/1999/xhtml"><head><title>'
        + _xml_escape_text(title or "")
        + "</title></head><body>"
        + body
        + "</body></html>"
    )
    return doc.encode("utf-8"), parser.images


def strip_missing_images(xhtml: str, missing_hrefs: set[str]) -> str:
    """Remove <img> tags whose download failed to keep EPUB references valid."""
    if not missing_hrefs:
        return xhtml
    for href in missing_hrefs:
        xhtml = re.sub(r'<img\b[^>]*\bsrc="' + re.escape(href) + r'"[^>]*/>', "", xhtml)
    return xhtml


def visible_text_bytes(fragment: str) -> int:
    text = re.sub(r"<[^>]+>", "", fragment or "")
    return len(re.sub(r"\s+", "", html.unescape(text)).encode("utf-8"))

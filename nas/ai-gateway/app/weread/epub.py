"""Minimal EPUB 3 packer for WeRead books (stored ZIP, firmware friendly)."""
from __future__ import annotations

import os
import zipfile
from dataclasses import dataclass, field
from pathlib import Path
from xml.sax.saxutils import escape as _xml_escape

_XML_HEADER = '<?xml version="1.0" encoding="UTF-8"?>\n'
_CONTAINER = (
    _XML_HEADER
    + '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
    '<rootfiles><rootfile full-path="OEBPS/content.opf" '
    'media-type="application/oebps-package+xml"/></rootfiles></container>'
)
_STYLES = """html, body { margin: 0; padding: 0; }
body { font-family: serif; line-height: 1.7; }
h1, h2, h3, h4, h5, h6 { font-weight: bold; margin: 0.9em 0 0.5em; }
p { margin: 0; text-indent: 2em; }
img { max-width: 100%; height: auto; }
blockquote { margin: 0.8em 2em; }
"""


def _esc(text: str) -> str:
    return _xml_escape(text or "")


@dataclass
class Chapter:
    title: str
    xhtml: bytes


@dataclass
class ImageAsset:
    href: str
    data: bytes
    media_type: str


@dataclass
class EpubBook:
    book_id: str
    title: str
    author: str = ""
    chapters: list[Chapter] = field(default_factory=list)
    images: list[ImageAsset] = field(default_factory=list)
    cover_href: str = ""
    cover_media_type: str = ""
    cover_data: bytes = b""


def build_epub(book: EpubBook, out_path: Path) -> Path:
    """Write a stored (uncompressed) EPUB atomically to ``out_path``."""
    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_name(out_path.name + ".tmp")

    nav_items = []
    manifest_items = [
        '<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>',
        '<item id="style" href="styles.css" media-type="text/css"/>',
    ]
    spine_items = []
    for idx, chapter in enumerate(book.chapters):
        name = f"ch{idx:06d}.xhtml"
        nav_items.append(f'<li><a href="{name}">{_esc(chapter.title)}</a></li>')
        manifest_items.append(
            f'<item id="ch{idx:06d}" href="{name}" media-type="application/xhtml+xml"/>'
        )
        spine_items.append(f'<itemref idref="ch{idx:06d}"/>')

    for idx, image in enumerate(book.images):
        manifest_items.append(
            f'<item id="img{idx:06d}" href="{_esc(image.href)}" media-type="{_esc(image.media_type)}"/>'
        )
    if book.cover_href:
        manifest_items.append(
            f'<item id="cover-image" href="{_esc(book.cover_href)}" '
            f'media-type="{_esc(book.cover_media_type)}" properties="cover-image"/>'
        )

    nav_xhtml = (
        _XML_HEADER
        + '<html xmlns="http://www.w3.org/1999/xhtml" '
        'xmlns:epub="http://www.idpf.org/2007/ops"><head><title>'
        + _esc(book.title)
        + '</title></head><body><nav epub:type="toc"><ol>'
        + "".join(nav_items)
        + "</ol></nav></body></html>"
    )
    opf = (
        _XML_HEADER
        + '<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="book-id">'
        '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
        f'<dc:identifier id="book-id">{_esc(book.book_id)}</dc:identifier>'
        f"<dc:title>{_esc(book.title)}</dc:title>"
        f"<dc:creator>{_esc(book.author or '微信读书')}</dc:creator>"
        "<dc:language>zh-CN</dc:language>"
        '<meta property="dcterms:modified">2026-01-01T00:00:00Z</meta>'
        "</metadata><manifest>"
        + "".join(manifest_items)
        + "</manifest><spine>"
        + "".join(spine_items)
        + "</spine></package>"
    )

    try:
        with zipfile.ZipFile(tmp_path, "w", compression=zipfile.ZIP_STORED) as zf:
            zf.writestr("mimetype", "application/epub+zip")
            zf.writestr("META-INF/container.xml", _CONTAINER)
            zf.writestr("OEBPS/content.opf", opf)
            zf.writestr("OEBPS/nav.xhtml", nav_xhtml)
            zf.writestr("OEBPS/styles.css", _STYLES)
            for idx, chapter in enumerate(book.chapters):
                zf.writestr(f"OEBPS/ch{idx:06d}.xhtml", chapter.xhtml)
            for image in book.images:
                zf.writestr(f"OEBPS/{image.href}", image.data)
            if book.cover_href and book.cover_data:
                zf.writestr(f"OEBPS/{book.cover_href}", book.cover_data)
        os.replace(tmp_path, out_path)
    except Exception:
        try:
            tmp_path.unlink()
        except OSError:
            pass
        raise
    return out_path

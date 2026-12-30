"""Unified Document model shared by minutes, transcripts and future outputs.

Every feature output (minutes, transcripts, todos export, news, notes) is a
Document {title, blocks[]} so display, export, printing (N3) and archiving reuse
one renderer instead of feature-specific code.
"""
from __future__ import annotations

import io
import zipfile
from xml.sax.saxutils import escape

from .db import connect, dumps, loads, new_id, now_iso

SOURCES = ("minutes", "transcript", "note", "todo", "news")


class DocumentError(Exception):
    pass


def normalize_blocks(blocks: list[dict] | None) -> list[dict]:
    result: list[dict] = []
    for block in blocks or []:
        if not isinstance(block, dict):
            continue
        kind = block.get("type")
        if kind in ("heading", "paragraph"):
            text = str(block.get("text", "")).strip()
            if text:
                result.append({"type": kind, "text": text, **({"level": int(block.get("level", 1))} if kind == "heading" else {})})
        elif kind in ("bullets", "numbered"):
            items = [str(i).strip() for i in block.get("items", []) if str(i).strip()]
            if items:
                result.append({"type": kind, "items": items})
    return result


def create_document(device_id: str, source: str, title: str, blocks: list[dict], meta: dict | None = None) -> dict:
    blocks = normalize_blocks(blocks)
    doc_id = new_id("d")
    ts = now_iso()
    with connect() as con:
        con.execute(
            "INSERT INTO documents(id, device_id, source, title, blocks, meta, created_at, updated_at) "
            "VALUES(?,?,?,?,?,?,?,?)",
            (doc_id, device_id or "", source or "note", (title or "未命名文档")[:200], dumps(blocks), dumps(meta or {}), ts, ts),
        )
    return get_document(doc_id) or {}


def get_document(doc_id: str) -> dict | None:
    with connect() as con:
        row = con.execute("SELECT * FROM documents WHERE id=?", (doc_id,)).fetchone()
    if row is None:
        return None
    return {
        "id": row["id"],
        "device_id": row["device_id"],
        "source": row["source"],
        "title": row["title"],
        "blocks": loads(row["blocks"], []),
        "meta": loads(row["meta"], {}),
        "created_at": row["created_at"],
        "updated_at": row["updated_at"],
    }


def list_documents(device_id: str | None = None, source: str | None = None, limit: int = 30) -> list[dict]:
    clauses, params = [], []
    if device_id:
        clauses.append("device_id=?")
        params.append(device_id)
    if source:
        clauses.append("source=?")
        params.append(source)
    where = (" WHERE " + " AND ".join(clauses)) if clauses else ""
    params.append(max(1, min(limit, 100)))
    with connect() as con:
        rows = con.execute(
            f"SELECT id, device_id, source, title, meta, created_at, updated_at FROM documents{where} "
            "ORDER BY created_at DESC LIMIT ?",
            params,
        ).fetchall()
    return [
        {
            "id": r["id"],
            "device_id": r["device_id"],
            "source": r["source"],
            "title": r["title"],
            "meta": loads(r["meta"], {}),
            "created_at": r["created_at"],
            "updated_at": r["updated_at"],
        }
        for r in rows
    ]


def delete_document(doc_id: str) -> bool:
    with connect() as con:
        cur = con.execute("DELETE FROM documents WHERE id=?", (doc_id,))
        return cur.rowcount > 0


# ------------------------------------------------------------------ rendering

def render_text(doc: dict) -> str:
    lines = [doc["title"], ""]
    for block in doc.get("blocks", []):
        kind = block.get("type")
        if kind == "heading":
            lines.append(block["text"])
            lines.append("")
        elif kind == "paragraph":
            lines.append(block["text"])
            lines.append("")
        elif kind == "bullets":
            lines.extend(f"- {item}" for item in block["items"])
            lines.append("")
        elif kind == "numbered":
            lines.extend(f"{idx}. {item}" for idx, item in enumerate(block["items"], 1))
            lines.append("")
    return "\n".join(lines).strip() + "\n"


def render_markdown(doc: dict) -> str:
    lines = [f"# {doc['title']}", ""]
    for block in doc.get("blocks", []):
        kind = block.get("type")
        if kind == "heading":
            level = min(max(int(block.get("level", 1)) + 1, 2), 4)
            lines.extend([f"{'#' * level} {block['text']}", ""])
        elif kind == "paragraph":
            lines.extend([block["text"], ""])
        elif kind == "bullets":
            lines.extend(f"- {item}" for item in block["items"])
            lines.append("")
        elif kind == "numbered":
            lines.extend(f"{idx}. {item}" for idx, item in enumerate(block["items"], 1))
            lines.append("")
    return "\n".join(lines).strip() + "\n"


def _docx_paragraph(text: str, *, bold: bool = False, size_half_points: int | None = None, bullet: bool = False) -> str:
    props = []
    if bold:
        props.append("<w:b/>")
    if size_half_points:
        props.append(f'<w:sz w:val="{size_half_points}"/><w:szCs w:val="{size_half_points}"/>')
    ppr = '<w:pPr><w:spacing w:after="120"/></w:pPr>'
    if bullet:
        ppr = '<w:pPr><w:ind w:left="420" w:hanging="210"/><w:spacing w:after="80"/></w:pPr>'
    rpr = f"<w:rPr>{''.join(props)}</w:rPr>" if props else ""
    prefix = "• " if bullet else ""
    return f"<w:p>{ppr}<w:r>{rpr}<w:t xml:space=\"preserve\">{escape(prefix + text)}</w:t></w:r></w:p>"


def render_docx(doc: dict) -> bytes:
    """Minimal WordprocessingML package (no python-docx dependency)."""
    paragraphs = [_docx_paragraph(doc["title"], bold=True, size_half_points=32)]
    for block in doc.get("blocks", []):
        kind = block.get("type")
        if kind == "heading":
            paragraphs.append(_docx_paragraph(block["text"], bold=True, size_half_points=26))
        elif kind == "paragraph":
            paragraphs.append(_docx_paragraph(block["text"]))
        elif kind == "bullets":
            paragraphs.extend(_docx_paragraph(item, bullet=True) for item in block["items"])
        elif kind == "numbered":
            paragraphs.extend(_docx_paragraph(f"{idx}. {item}", bullet=False) for idx, item in enumerate(block["items"], 1))

    document_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">'
        "<w:body>" + "".join(paragraphs) + '<w:sectPr><w:pgSz w:w="11906" w:h="16838"/>'
        '<w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440"/></w:sectPr>'
        "</w:body></w:document>"
    )
    content_types = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
        '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
        '<Default Extension="xml" ContentType="application/xml"/>'
        '<Override PartName="/word/document.xml" '
        'ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>'
        "</Types>"
    )
    rels = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" '
        'Target="word/document.xml"/></Relationships>'
    )
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("[Content_Types].xml", content_types)
        zf.writestr("_rels/.rels", rels)
        zf.writestr("word/document.xml", document_xml)
    return buf.getvalue()


def export_document(doc: dict, fmt: str) -> tuple[bytes, str, str]:
    fmt = (fmt or "md").lower()
    if fmt == "docx":
        return (
            render_docx(doc),
            "application/vnd.openxmlformats-officedocument.wordprocessingml.document",
            "docx",
        )
    if fmt == "txt":
        return render_text(doc).encode("utf-8"), "text/plain; charset=utf-8", "txt"
    return render_markdown(doc).encode("utf-8"), "text/markdown; charset=utf-8", "md"

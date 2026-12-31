"""WeRead web protocol helpers, ported from CrossMux / Y1 reference behavior.

Pure functions only (no I/O) so they can be unit-tested without network or a
logged-in account.  The protocol is an unofficial web client contract and can
change at any time; everything protocol-specific lives in this module.
"""
from __future__ import annotations

import base64
import hashlib
import json
import re
import time
from typing import Iterable
from urllib.parse import urlsplit

HOST = "https://weread.qq.com"
USER_AGENT = (
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/135.0.0.0 Safari/537.36 Edg/135.0.0.0"
)
QR_CONFIRM_URL = HOST + "/web/confirm?uid={uid}"

_PSVTS_RE = re.compile(rb'"psvts"\s*:\s*"([A-Za-z0-9_-]+)"')
_B64_URL_KEEP = re.compile(r"[^A-Za-z0-9+/=]")
_URL_SAFE = set("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~")


def encode_id(value: str) -> str:
    """Port of WeRead web's obfuscated ``e()`` id encoder.

    Used for reader URLs ``/web/reader/{e(bookId)}k{e(chapterUid)}`` and for the
    ``b`` / ``c`` / ``pc`` fields of chapter requests. Plain md5 hex is NOT
    accepted by the server (returns 404 on the reader page).
    """
    text = str(value)
    if not text:
        return ""
    digest = hashlib.md5(text.encode("utf-8")).hexdigest()
    out = digest[:3]
    if text.isdigit():
        kind = "3"
        chunks = []
        for start in range(0, len(text), 9):
            part = text[start : start + 9]
            chunks.append(format(int(part, 10), "x"))
    else:
        kind = "4"
        # charCodeAt() semantics: UTF-16 code units, hex without padding.
        units = text.encode("utf-16-le")
        chunks = ["".join(format(int.from_bytes(units[i : i + 2], "little"), "x") for i in range(0, len(units), 2))]
    out += kind + "2" + digest[-2:]
    for index, chunk in enumerate(chunks):
        out += format(len(chunk), "02x") + chunk
        if index < len(chunks) - 1:
            out += "g"
    if len(out) < 20:
        out += digest[: 20 - len(out)]
    return out + hashlib.md5(out.encode("utf-8")).hexdigest()[:3]


def url_encode(value: str) -> str:
    out = []
    for ch in str(value):
        if ch in _URL_SAFE:
            out.append(ch)
        else:
            out.append("".join(f"%{b:02X}" for b in ch.encode("utf-8")))
    return "".join(out)


def sign_query(query: str) -> str:
    """Reversible-ish query signature used in the content request body."""
    a = b = 0x15051505
    length = len(query)
    i = length
    while i > 1:
        cur = ord(query[i - 1])
        prev = ord(query[i - 2])
        a = (a ^ (cur << ((length - i + 1) % 30))) & 0x7FFFFFFF
        b = (b ^ (prev << ((i - 1) % 30))) & 0x7FFFFFFF
        i -= 2
    return "%x" % (a + b)


def _decimal_digits(n: int) -> int:
    return len(str(n))


def swap_positions(length: int, tail: bytes) -> list[int]:
    """Decode swap position pairs from the trailing bytes of a chapter block."""
    if length < 4:
        return []
    if length < 11:
        return [0, 2]
    expected_tail = min(4, (length + 9) // 10)
    if len(tail) != expected_tail:
        return []
    decimal = ""
    for i in range(expected_tail, 0, -1):
        value = tail[i - 1]
        transformed = 0
        for bit in range(8):
            if (value >> bit) & 1:
                transformed += 1 << (2 * bit)
        decimal += str(transformed)
    modulus = length - expected_tail - 2
    if modulus <= 0:
        return []
    step = _decimal_digits(modulus)
    out: list[int] = []
    i = 0
    while len(out) < 10 and i + step < len(decimal):
        out.append(int(decimal[i : i + step]) % modulus)
        out.append(int(decimal[i + 1 : i + 1 + step]) % modulus)
        i += step
    return out


def reverse_swaps(data: bytes) -> bytes | None:
    """Undo the server's character shuffle. Returns None when malformed."""
    length = len(data)
    if length < 4:
        return None
    tail_len = min(4, (length + 9) // 10)
    buf = bytearray(data)
    positions = swap_positions(length, bytes(buf[length - tail_len :]))
    if not positions or len(positions) % 2:
        return None
    # Must restore in reverse order; pairs may overlap.
    for pair in range(len(positions), 1, -2):
        for delta in (1, 0):
            left = positions[pair - 1] + delta
            right = positions[pair - 2] + delta
            if left >= length or right >= length:
                continue
            buf[left], buf[right] = buf[right], buf[left]
    return bytes(buf)


def b64url_decode(data: bytes) -> bytes:
    """Decode the chapter payload base64.

    The unshuffled payload is standard base64 (``+`` / ``/``) but some paths emit
    the URL-safe alphabet (``-`` / ``_``); accept both and normalize padding.
    """
    text = data.decode("latin-1") if isinstance(data, (bytes, bytearray)) else str(data)
    text = text.replace("-", "+").replace("_", "/")
    cleaned = _B64_URL_KEEP.sub("", text).rstrip("=")
    cleaned += "=" * (-len(cleaned) % 4)
    try:
        return base64.b64decode(cleaned.encode("ascii"), validate=False)
    except Exception:
        return b""


def validate_shard(raw: bytes) -> bool:
    """Each shard is ``md5(payload) + payload`` (md5 as 32 ascii hex chars)."""
    if not raw or len(raw) <= 32:
        return False
    expected = raw[:32].decode("ascii", "ignore").strip().lower()
    actual = hashlib.md5(raw[32:]).hexdigest()
    return expected == actual


def _shard_body(shards: Iterable[bytes]) -> bytes:
    out = bytearray()
    skip_first = True
    for shard in shards:
        body = shard[32:]
        if skip_first:
            skip_first = False
            if body:
                body = body[1:]
        out.extend(body)
    return bytes(out)


def decode_chapter_shards(shards: list[bytes]) -> bytes | None:
    """Join shards -> reverse swaps -> base64url decode."""
    if not shards or any(not validate_shard(s) for s in shards):
        return None
    joined = _shard_body(shards)
    unswapped = reverse_swaps(joined)
    if unswapped is None:
        return None
    return b64url_decode(unswapped)


def make_content_body(book_id: str, chapter_uid: str, psvts: str, now: int | None = None) -> str:
    """Build the signed JSON body for /web/book/chapter/* requests."""
    timestamp = int(now if now is not None else time.time())
    b = encode_id(book_id)
    c = encode_id(chapter_uid)
    ct = encode_id(str(timestamp))
    if ct == psvts:
        timestamp += 1
        ct = encode_id(str(timestamp))
    r = (int(time.time() * 1000) % 10000) ** 2
    query = (
        f"b={b}&c={c}&ct={timestamp}&pc={ct}&prevChapter=false"
        f"&ps={url_encode(psvts)}&r={r}&sc=1&st=0"
    )
    s = sign_query(query)
    return json.dumps(
        {
            "b": b,
            "c": c,
            "r": r,
            "ct": timestamp,
            "ps": psvts,
            "pc": ct,
            "sc": 1,
            "prevChapter": "false",
            "st": 0,
            "s": s,
        },
        separators=(",", ":"),
    )


def extract_psvts(body: bytes) -> str | None:
    match = _PSVTS_RE.search(body or b"")
    return match.group(1).decode("ascii") if match else None


def is_safe_token(value: str) -> bool:
    return bool(value) and len(value) <= 256 and all(c.isalnum() or c in "_-" for c in value)


def normalize_cover_url(source: str) -> str:
    """Normalize shelf/detail cover URL to https; accept extension-less CDN paths."""
    return _normalize_https(source, require_image_ext=False)


def normalize_image_url(source: str) -> tuple[str, str] | None:
    """Normalize chapter image URL; returns (url, 'jpg'|'png') or None."""
    url = _normalize_https(source, require_image_ext=True)
    if not url:
        return None
    ext = image_ext(url)
    return (url, ext) if ext else None


def image_ext(url: str) -> str | None:
    try:
        path = urlsplit(url).path.lower()
    except ValueError:
        return None
    if path.endswith(".jpg") or path.endswith(".jpeg"):
        return "jpg"
    if path.endswith(".png"):
        return "png"
    return None


def _normalize_https(source: str, *, require_image_ext: bool) -> str:
    if not source:
        return ""
    text = str(source).strip()
    if text.startswith("//"):
        text = "https:" + text
    if not text.lower().startswith("https://"):
        return ""
    text = text.replace("&amp;", "&").split("#", 1)[0]
    if any(ch in text for ch in " \t\r\n\"'<>\\"):
        return ""
    try:
        parts = urlsplit(text)
    except ValueError:
        return ""
    host = (parts.hostname or "").lower()
    if not host or "." not in host or not re.fullmatch(r"[a-z0-9.-]+", host):
        return ""
    if not parts.path or parts.path.endswith("/"):
        return ""
    if require_image_ext and not image_ext(text):
        return ""
    return text


def classify_primary_response(raw: bytes) -> str:
    """Classify e_0 response: json_meta | json_error | zip | shard | session | invalid."""
    if not raw:
        return "invalid"
    stripped = raw.lstrip()
    if stripped[:1] == b"{":
        if b"-2012" in raw:
            return "session"
        try:
            doc = json.loads(raw.decode("utf-8", "replace"))
        except Exception:
            return "invalid"
        if isinstance(doc, dict):
            if doc.get("bookId") or doc.get("book_id"):
                return "json_meta"
            errcode = doc.get("errcode", doc.get("errCode"))
            if errcode == -2012:
                return "session"
            return "json_error"
        return "invalid"
    if raw[:4] == b"PK\x03\x04":
        return "zip"
    if validate_shard(raw):
        return "shard"
    return "invalid"


def empty_object(raw: bytes) -> bool:
    return raw.strip() in (b"{}", b"")

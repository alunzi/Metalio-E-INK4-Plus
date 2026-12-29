"""SQLite persistence for runs, editions and articles."""
from __future__ import annotations

import json
import sqlite3
from pathlib import Path

SCHEMA = """
CREATE TABLE IF NOT EXISTS runs (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    trigger TEXT NOT NULL,
    started_at TEXT NOT NULL,
    finished_at TEXT,
    status TEXT NOT NULL,
    error TEXT,
    summary_json TEXT
);
CREATE TABLE IF NOT EXISTS editions (
    date TEXT PRIMARY KEY,
    published_at TEXT NOT NULL,
    item_count INTEGER NOT NULL,
    json_path TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS articles (
    id TEXT PRIMARY KEY,
    edition_date TEXT NOT NULL,
    url TEXT,
    title TEXT NOT NULL,
    source TEXT NOT NULL,
    category TEXT NOT NULL,
    published_at TEXT,
    digest TEXT NOT NULL,
    blocks_json TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_articles_edition ON articles(edition_date);
"""


def _connect(db_path: Path) -> sqlite3.Connection:
    db_path.parent.mkdir(parents=True, exist_ok=True)
    conn = sqlite3.connect(str(db_path), timeout=10)
    conn.row_factory = sqlite3.Row
    return conn


def init_db(db_path: Path) -> None:
    with _connect(db_path) as conn:
        conn.executescript(SCHEMA)


def record_run_start(db_path: Path, trigger: str, started_at: str) -> int:
    with _connect(db_path) as conn:
        cur = conn.execute(
            "INSERT INTO runs (trigger, started_at, status) VALUES (?, ?, ?)",
            (trigger, started_at, "running"),
        )
        return int(cur.lastrowid)


def record_run_end(db_path: Path, run_id: int, status: str, finished_at: str,
                   error: str | None = None, summary: dict | None = None) -> None:
    with _connect(db_path) as conn:
        conn.execute(
            "UPDATE runs SET finished_at = ?, status = ?, error = ?, summary_json = ? WHERE id = ?",
            (finished_at, status, error, json.dumps(summary or {}, ensure_ascii=False), run_id),
        )


def save_edition(db_path: Path, date: str, published_at: str, item_count: int,
                 json_path: str, items: list[dict]) -> None:
    with _connect(db_path) as conn:
        conn.execute(
            "INSERT INTO editions (date, published_at, item_count, json_path) VALUES (?, ?, ?, ?) "
            "ON CONFLICT(date) DO UPDATE SET published_at = excluded.published_at, "
            "item_count = excluded.item_count, json_path = excluded.json_path",
            (date, published_at, item_count, json_path),
        )
        conn.execute("DELETE FROM articles WHERE edition_date = ?", (date,))
        rows = [
            (
                item["id"],
                date,
                item.get("url"),
                item["title"],
                item["source"],
                item.get("category") or "要闻",
                item.get("published_at"),
                item.get("digest") or "",
                json.dumps(item.get("blocks") or [], ensure_ascii=False),
            )
            for item in items
        ]
        conn.executemany(
            "INSERT OR REPLACE INTO articles (id, edition_date, url, title, source, category, "
            "published_at, digest, blocks_json) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
            rows,
        )


def purge_before(db_path: Path, cutoff_date: str) -> int:
    """Delete editions/articles dated strictly before cutoff_date; returns rows removed."""
    if not db_path.exists():
        return 0
    with _connect(db_path) as conn:
        removed = conn.execute("DELETE FROM articles WHERE edition_date < ?", (cutoff_date,)).rowcount
        removed += conn.execute("DELETE FROM editions WHERE date < ?", (cutoff_date,)).rowcount
    return removed


def list_editions(db_path: Path, limit: int) -> list[dict]:
    if not db_path.exists():
        return []
    with _connect(db_path) as conn:
        rows = conn.execute(
            "SELECT date, published_at, item_count FROM editions ORDER BY date DESC LIMIT ?",
            (max(1, limit),),
        ).fetchall()
    return [dict(row) for row in rows]


def latest_edition(db_path: Path) -> dict | None:
    if not db_path.exists():
        return None
    with _connect(db_path) as conn:
        row = conn.execute(
            "SELECT date, published_at, item_count, json_path FROM editions ORDER BY date DESC LIMIT 1"
        ).fetchone()
        return dict(row) if row else None


def latest_run(db_path: Path) -> dict | None:
    if not db_path.exists():
        return None
    with _connect(db_path) as conn:
        row = conn.execute(
            "SELECT id, trigger, started_at, finished_at, status, error, summary_json "
            "FROM runs ORDER BY id DESC LIMIT 1"
        ).fetchone()
        if not row:
            return None
        data = dict(row)
        try:
            data["summary"] = json.loads(data.pop("summary_json") or "{}")
        except ValueError:
            data["summary"] = {}
        return data

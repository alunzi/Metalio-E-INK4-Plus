"""给已有录音归档目录补上 AI 纪要主题。

新录音在生成纪要后会自动重命名目录；这个模块把之前只带时间的旧目录按
info.json 里的 minutes_title 补成 ``时间_主题``，并同步数据库里的
archive_dir。可重复执行：网关每次启动（main.py lifespan）会自动跑一遍，
也可以手动执行。旧版 info.json（命中本功能之前的版本）里同样有
minutes_title 字段，所以历史目录都能补上。

用法（在 nas/ai-gateway 目录）::

    docker compose exec gateway python -m app.rename_archive
"""
from __future__ import annotations

import json
import logging
from pathlib import Path

from . import archive, db
from .config import get_settings

logger = logging.getLogger(__name__)


def _update_db_archive_dir(file_id: str, new_dir: Path) -> None:
    if not file_id:
        return
    try:
        with db.connect() as con:
            row = con.execute("SELECT meta FROM device_files WHERE id=?", (file_id,)).fetchone()
            if row is None:
                return
            meta = json.loads(row["meta"] or "{}")
            meta["archive_dir"] = str(new_dir)
            con.execute(
                "UPDATE device_files SET meta=?, updated_at=? WHERE id=?",
                (json.dumps(meta, ensure_ascii=False), db.now_iso(), file_id),
            )
    except Exception as exc:  # 数据库不可用不影响文件重命名
        print(f"[warn] 更新数据库失败 {file_id}: {exc}")


def apply_pending_titles() -> tuple[int, int]:
    """把缺主题的旧录音目录补成 ``时间_主题``（幂等）；返回 (重命名数, 跳过数)。"""
    root = get_settings().archive_dir / "recordings"
    if not root.is_dir():
        return 0, 0
    renamed = 0
    skipped = 0
    for info_path in sorted(root.glob("*/*/*/info.json")):
        try:
            info = json.loads(info_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            skipped += 1
            continue
        title = str(info.get("minutes_title") or "").strip()
        if not title:
            skipped += 1
            continue
        folder = info_path.parent
        new_dir = archive.apply_minutes_title(folder, title)
        if new_dir == folder:
            skipped += 1
            continue
        info["archive_dir"] = str(new_dir)
        archive._atomic_write(new_dir / "info.json", json.dumps(info, ensure_ascii=False, indent=2).encode("utf-8"))
        _update_db_archive_dir(str(info.get("file_id") or ""), new_dir)
        logger.info("rename archive folder: %s -> %s", folder.name, new_dir.name)
        renamed += 1
    return renamed, skipped


def main() -> int:
    root = get_settings().archive_dir / "recordings"
    if not root.is_dir():
        print(f"归档目录不存在: {root}")
        return 0
    renamed, skipped = apply_pending_titles()
    print(f"完成：重命名 {renamed} 个，跳过 {skipped} 个")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

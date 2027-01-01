"""Recording pipeline: WAV -> transcript document -> LLM minutes document."""
from __future__ import annotations

import asyncio
import logging
import re
from pathlib import Path

from . import archive, audio, devices, documents
from .live import join_text
from .timeutil import now_iso, now_local

logger = logging.getLogger(__name__)

MINUTES_SYSTEM_PROMPT = """你是一名严谨的中文会议秘书。请把给定的录音转写文本整理成会议纪要。
只输出一个 JSON 对象，结构如下（不要输出任何解释或 Markdown 代码块）：
{
  "title": "纪要标题（10-20字，概括主题）",
  "summary": "两到四句话的总体摘要",
  "decisions": ["明确的结论或决议，每条一句话"],
  "todos": [{"title": "待办事项", "owner": "负责人，没有就留空", "due": "时间，没有就留空"}],
  "sections": [{"heading": "议题小标题", "points": ["该议题下的要点，每条一句话"]}]
}
规则：
1. 转写文本来自语音识别，可能有同音错别字（例如把「阅读器」识别成「月度器」、「待办」识别成「代办」）；请结合上下文先纠正明显的同音错字再整理，不要改写原意，也不要编造未提及的信息。
2. 只根据转写文本提炼，没有的内容用空数组；待办尽量用动词开头；语言简洁。
3. title 直接作为 NAS 归档目录主题，用简短名词短语，不要带引号或标点。"""


def _fallback_summary(transcript: str) -> str:
    clean = re.sub(r"\s+", " ", transcript).strip()
    return (clean[:180] + "…") if len(clean) > 180 else clean


def _normalize_minutes(data: dict | None, title: str, transcript: str) -> dict:
    data = data or {}

    def clean_list(value, limit=12) -> list[str]:
        if not isinstance(value, list):
            return []
        items = []
        for entry in value:
            text = re.sub(r"\s+", " ", str(entry or "")).strip()
            if text:
                items.append(text[:300])
        return items[:limit]

    todos = []
    raw_todos = data.get("todos")
    if isinstance(raw_todos, list):
        for entry in raw_todos[:12]:
            if isinstance(entry, dict):
                todo_title = str(entry.get("title", "")).strip()
                if not todo_title:
                    continue
                todos.append(
                    {
                        "title": todo_title[:200],
                        "owner": str(entry.get("owner", "") or "").strip()[:50],
                        "due": str(entry.get("due", "") or "").strip()[:50],
                    }
                )
            elif isinstance(entry, str) and entry.strip():
                todos.append({"title": entry.strip()[:200], "owner": "", "due": ""})
    sections = []
    raw_sections = data.get("sections")
    if isinstance(raw_sections, list):
        for entry in raw_sections[:12]:
            if not isinstance(entry, dict):
                continue
            heading = str(entry.get("heading", "") or "").strip()[:100]
            points = clean_list(entry.get("points"), limit=10)
            if heading and points:
                sections.append({"heading": heading, "points": points})
    summary = re.sub(r"\s+", " ", str(data.get("summary", "") or "")).strip()[:800]
    return {
        "title": re.sub(r"\s+", " ", str(data.get("title", "") or "")).strip()[:60] or title,
        "summary": summary or _fallback_summary(transcript),
        "decisions": clean_list(data.get("decisions")),
        "todos": todos,
        "sections": sections,
        "fallback": not bool(data),
    }


def _transcript_blocks(text: str) -> list[dict]:
    blocks: list[dict] = []
    paragraphs = [p.strip() for p in re.split(r"\n+", text) if p.strip()]
    for para in paragraphs:
        while len(para) > 260:
            cut = max(para.rfind(ch, 0, 260) for ch in "。！？!?；;")
            cut = cut + 1 if cut > 60 else 260
            blocks.append({"type": "paragraph", "text": para[:cut].strip()})
            para = para[cut:].strip()
        if para:
            blocks.append({"type": "paragraph", "text": para})
    return blocks


def minutes_blocks(minutes: dict) -> list[dict]:
    blocks: list[dict] = [{"type": "heading", "text": "摘要"}, {"type": "paragraph", "text": minutes["summary"]}]
    if minutes["decisions"]:
        blocks += [{"type": "heading", "text": "结论与决议"}, {"type": "bullets", "items": minutes["decisions"]}]
    if minutes["todos"]:
        items = []
        for todo in minutes["todos"]:
            extra = " ".join(x for x in (todo.get("owner"), todo.get("due")) if x)
            items.append(f"{todo['title']}（{extra}）" if extra else todo["title"])
        blocks += [{"type": "heading", "text": "待办事项"}, {"type": "bullets", "items": items}]
    for section in minutes["sections"]:
        blocks += [{"type": "heading", "text": section["heading"]}, {"type": "bullets", "items": section["points"]}]
    return blocks


async def process_recording(task: dict, jobs) -> dict:
    from .services import get_services

    services = get_services()
    task_id = task["id"]
    device_id = task["device_id"]
    file_id = str((task.get("payload") or {}).get("file_id", ""))
    file = devices.get_file(file_id)
    if not file:
        raise RuntimeError("录音文件不存在")

    # 先把原始录音复制到 NAS 可读的归档目录（后续转写失败也能拿到录音）
    jobs.update(task_id, progress=0.08, message="归档录音")
    archive_dir: Path | None = None
    try:
        archive_dir = await asyncio.to_thread(archive.archive_recording, file)
        devices.update_file(file_id, meta={**(file.get("meta") or {}), "archive_dir": str(archive_dir)})
    except Exception:
        logger.exception("archive recording failed for %s", file_id)

    jobs.update(task_id, progress=0.15, message="读取录音")
    pcm = await asyncio.to_thread(audio.read_wav_pcm16, file["path"])
    if not pcm:
        raise RuntimeError("录音为空")
    duration_ms = audio.pcm_duration_ms(pcm)
    devices.update_file(file_id, status="transcribing", duration_ms=duration_ms)

    jobs.update(task_id, progress=0.25, message="语音转写中")
    payload = task.get("payload") or {}
    live_text = str(payload.get("live_text") or "").strip()
    try:
        live_pcm_bytes = int(payload.get("live_pcm_bytes") or 0)
    except (TypeError, ValueError):
        live_pcm_bytes = 0
    transcript = ""
    if live_text and 0 < live_pcm_bytes <= len(pcm):
        covered = min(live_pcm_bytes, len(pcm)) & ~1
        tail = pcm[covered:]
        if len(tail) >= 1600:
            jobs.update(task_id, progress=0.45, message="转写最后一段")
            try:
                tail_text = (await services.asr.transcribe(tail)).strip()
                transcript = join_text(live_text, tail_text)
            except Exception:
                logger.exception("tail transcribe failed for %s, fallback full", file_id)
                transcript = ""
        else:
            transcript = live_text
        if transcript:
            logger.info(
                "recording %s resumed live transcript: covered=%.1fs tail=%.1fs",
                file_id,
                covered / 32000,
                len(tail) / 32000,
            )
    if not transcript:
        transcript = (await services.asr.transcribe(pcm)).strip()
    if not transcript:
        raise RuntimeError("转写结果为空，可能是录音太短或没有人声")
    devices.update_file(file_id, status="transcribed", text=transcript, duration_ms=duration_ms)
    if archive_dir is not None:
        try:
            await asyncio.to_thread(archive.write_transcript, archive_dir, transcript)
        except Exception:
            logger.exception("archive transcript failed for %s", file_id)

    base_title = Path(file["name"]).stem or "录音"
    transcript_doc = documents.create_document(
        device_id,
        "transcript",
        f"转写：{base_title}",
        _transcript_blocks(transcript),
        meta={"file_id": file_id, "duration_ms": duration_ms, "char_count": len(transcript)},
    )

    jobs.update(task_id, progress=0.7, message="生成会议纪要")
    raw_minutes = await services.llm.complete_json(
        MINUTES_SYSTEM_PROMPT,
        f"录音标题：{base_title}\n\n转写文本：\n{transcript[:24000]}",
    )
    minutes = _normalize_minutes(raw_minutes, base_title, transcript)
    minutes_doc = documents.create_document(
        device_id,
        "minutes",
        minutes["title"],
        minutes_blocks(minutes),
        meta={
            "file_id": file_id,
            "transcript_document_id": transcript_doc["id"],
            "duration_ms": duration_ms,
            "fallback": minutes["fallback"],
            "todos": minutes["todos"],
        },
    )
    if archive_dir is not None:
        try:
            renamed = await asyncio.to_thread(archive.apply_minutes_title, archive_dir, minutes["title"])
            if renamed != archive_dir:
                logger.info("archive folder renamed: %s -> %s", archive_dir.name, renamed.name)
                archive_dir = renamed
                # 重新读取最新 meta，避免用任务开始时读到的旧快照覆盖掉期间写入的字段
                latest = devices.get_file(file_id) or {}
                devices.update_file(
                    file_id,
                    meta={**(latest.get("meta") or {}), "archive_dir": str(archive_dir)},
                )
            await asyncio.to_thread(archive.write_minutes, archive_dir, minutes_doc)
            await asyncio.to_thread(
                archive.write_info,
                archive_dir,
                {
                    "file_id": file_id,
                    "device_id": device_id,
                    "name": file["name"],
                    "size": file.get("size", 0),
                    "sha256": file.get("sha256", ""),
                    "duration_ms": duration_ms,
                    "recorded_at": file.get("created_at", ""),
                    "archived_at": now_iso(),
                    "transcript_document_id": transcript_doc["id"],
                    "minutes_document_id": minutes_doc["id"],
                    "minutes_title": minutes["title"],
                    "archive_dir": str(archive_dir),
                },
            )
        except Exception:
            logger.exception("archive minutes failed for %s", file_id)

    devices.update_file(file_id, status="done")
    return {
        "file_id": file_id,
        "duration_ms": duration_ms,
        "transcript_document_id": transcript_doc["id"],
        "minutes_document_id": minutes_doc["id"],
        "minutes_title": minutes["title"],
        "fallback": minutes["fallback"],
        "archive_dir": str(archive_dir) if archive_dir else "",
    }


def local_now() -> str:
    return now_local().strftime("%Y-%m-%d %H:%M")

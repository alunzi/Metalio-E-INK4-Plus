"""Daily scheduler and startup catch-up check."""
from __future__ import annotations

import logging
from datetime import datetime, timedelta
from zoneinfo import ZoneInfo

from apscheduler.schedulers.asyncio import AsyncIOScheduler
from apscheduler.triggers.cron import CronTrigger

from .config import Settings, get_settings
from .publisher import run_pipeline
from .store import latest_edition

log = logging.getLogger("news.scheduler")
_scheduler: AsyncIOScheduler | None = None


async def scheduled_job(trigger: str) -> None:
    result = await run_pipeline(trigger=trigger)
    log.info("job finished trigger=%s result=%s", trigger, result)


def start_scheduler() -> AsyncIOScheduler:
    global _scheduler
    settings = get_settings()
    tz = ZoneInfo(settings.tz)
    scheduler = AsyncIOScheduler(timezone=tz)
    scheduler.add_job(
        scheduled_job,
        CronTrigger.from_crontab(settings.cron, timezone=tz),
        kwargs={"trigger": "schedule"},
        id="daily",
        replace_existing=True,
        max_instances=1,
        coalesce=True,
        misfire_grace_time=3600,
    )
    scheduler.start()
    _scheduler = scheduler
    log.info("scheduler started cron=%s tz=%s", settings.cron, settings.tz)
    return scheduler


def stop_scheduler() -> None:
    global _scheduler
    if _scheduler is not None:
        _scheduler.shutdown(wait=False)
        _scheduler = None


def missed_run_today(settings: Settings) -> bool:
    """True when today's edition is missing and today's scheduled time already passed."""
    try:
        tz = ZoneInfo(settings.tz)
        now = datetime.now(tz)
        trigger = CronTrigger.from_crontab(settings.cron, timezone=tz)
        previous = trigger.get_next_fire_time(None, now - timedelta(days=1, seconds=1))
        if previous is None or previous > now or previous.date() != now.date():
            return False
        edition = latest_edition(settings.db_path)
        return not edition or edition["date"] != now.strftime("%Y-%m-%d")
    except Exception as exc:  # noqa: BLE001 - catch-up is best effort
        log.debug("catch-up check failed: %s", exc)
        return False

"""Metalio AI gateway: /config + /ws voice + checklist + device files + documents."""
from __future__ import annotations

import asyncio
import logging
from contextlib import asynccontextmanager

from fastapi import FastAPI

from . import db, devices, routers, ws_router
from .config import get_settings
from .services import get_services
from .weread.router import router as weread_router
from .weread.service import start_weread_service, stop_weread_service

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s %(message)s")


@asynccontextmanager
async def lifespan(app: FastAPI):
    get_settings()
    db.init_db()
    devices.ensure_storage_dirs()
    services = get_services()
    await services.jobs.start()
    await start_weread_service()
    warm = asyncio.create_task(services.asr.warmup(), name="asr-warmup")
    try:
        yield
    finally:
        warm.cancel()
        await stop_weread_service()
        await services.jobs.stop()


app = FastAPI(title="Metalio AI Gateway", version="0.1.0", lifespan=lifespan)
app.include_router(routers.router)
app.include_router(weread_router)
app.include_router(ws_router.router)

"""公众号（MP）HTTP 路由：设备只读接口 + 管理接口 + 管理页 /mp。"""
from __future__ import annotations

import hmac
import logging
import time

from fastapi import APIRouter, Request
from fastapi.responses import FileResponse, HTMLResponse, JSONResponse, PlainTextResponse, Response

from ..config import get_settings
from .protocol import MPError, MPNotSubscribed, MPRateLimited, MPSessionExpired
from .probe import run_probe
from .service import get_mp_service

logger = logging.getLogger(__name__)
router = APIRouter()


def _ok(data=None) -> JSONResponse:
    return JSONResponse({"code": 0, "msg": "", "data": data})


def _fail(message: str, status: int = 400, code: int | None = None, **extra) -> JSONResponse:
    payload = {"code": code if code is not None else status, "msg": message, **extra}
    return JSONResponse(payload, status_code=status)


def _admin_ok(request: Request) -> bool:
    token = get_settings().weread_admin_token
    if not token:
        return False
    provided = request.headers.get("x-admin-token") or request.query_params.get("token") or ""
    return hmac.compare_digest(provided.encode(), token.encode())


def _require_admin(request: Request) -> JSONResponse | None:
    if _admin_ok(request):
        return None
    if not get_settings().weread_admin_token:
        return _fail("未配置管理员令牌（ADMIN_TOKEN / WEREAD_ADMIN_TOKEN）", status=403)
    return _fail("管理令牌无效", status=401)


def _handle_error(exc: Exception) -> JSONResponse:
    if isinstance(exc, (MPRateLimited,)):
        return _fail(str(exc), status=429, code=429, retry_after=getattr(exc, "retry_after", 0))
    if isinstance(exc, (MPSessionExpired,)):
        return _fail(str(exc), status=401, code=401, logged_in=False)
    if isinstance(exc, MPNotSubscribed):
        return _fail(str(exc), status=404, code=404)
    if isinstance(exc, FileNotFoundError):
        return _fail("内容不存在", status=404, code=404)
    if isinstance(exc, MPError):
        return _fail(str(exc), status=400, code=400)
    logger.exception("mp unexpected error")
    return _fail("公众号服务内部错误", status=500, code=500)


async def _read_json(request: Request) -> dict:
    try:
        data = await request.json()
    except Exception:
        return {}
    return data if isinstance(data, dict) else {}


# ----------------------------------------------------------------- device API
@router.get("/api/mp/status")
async def mp_status() -> JSONResponse:
    try:
        data = await get_mp_service().status()
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return _ok(data)


@router.get("/api/mp/accounts")
async def mp_accounts() -> JSONResponse:
    service = get_mp_service()
    try:
        data = await service.device_accounts()
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return _ok(data)


@router.get("/api/mp/accounts/{mp_id}/articles")
async def mp_account_articles(mp_id: str, limit: int = 50, before: str = "") -> JSONResponse:
    try:
        before_value = int(before) if before else None
        data = get_mp_service().get_articles(mp_id, limit=limit, before=before_value)
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return _ok(data)


@router.get("/api/mp/articles/latest")
async def mp_articles_latest(limit: int = 50) -> JSONResponse:
    try:
        data = get_mp_service().latest(limit=limit)
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return _ok(data)


@router.get("/api/mp/articles/{article_id}")
async def mp_article_detail(article_id: str) -> JSONResponse:
    try:
        data = await get_mp_service().get_content(article_id)
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return _ok(data)


@router.get("/api/mp/covers/{mp_id}")
async def mp_cover(mp_id: str) -> Response:
    try:
        path = await get_mp_service().ensure_avatar(mp_id)
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    if path is None:
        return _fail("头像暂不可用", status=404, code=404)
    return FileResponse(path, media_type="image/jpeg")


@router.get("/api/mp/thumbs/{article_id}")
async def mp_thumb(article_id: str) -> Response:
    try:
        path = await get_mp_service().ensure_article_cover(article_id)
    except FileNotFoundError:
        return _fail("封面暂不可用", status=404, code=404)
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return FileResponse(path, media_type="image/jpeg")


@router.get("/api/mp/img/{article_id}/{index}")
async def mp_image(article_id: str, index: str) -> Response:
    try:
        path = get_mp_service().image_path(article_id, index)
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return FileResponse(path, media_type="image/jpeg")


# ----------------------------------------------------------------- admin API
@router.post("/api/mp/sync")
async def mp_sync(request: Request) -> JSONResponse:
    denied = _require_admin(request)
    if denied:
        return denied
    service = get_mp_service()
    try:
        status = await service.status()
        cooldown_until = int(status.get("cooldown_until") or 0)
        if cooldown_until > int(time.time()):
            when = time.strftime("%H:%M", time.localtime(cooldown_until))
            return _fail(f"微信读书风控冷却中，预计 {when} 后恢复", status=429, code=429, cooldown_until=cooldown_until)
        started = service.request_sync()
        return _ok({"started": started, "syncing": True})
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.post("/api/mp/accounts/{mp_id}")
async def mp_set_account(mp_id: str, request: Request) -> JSONResponse:
    denied = _require_admin(request)
    if denied:
        return denied
    body = await _read_json(request)
    try:
        account = get_mp_service().set_enabled(mp_id, bool(body.get("enabled", True)))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return _ok(account)


@router.delete("/api/mp/cache")
async def mp_clear_cache(request: Request) -> JSONResponse:
    denied = _require_admin(request)
    if denied:
        return denied
    try:
        result = get_mp_service().clear_cache()
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return _ok(result)


# ----------------------------------------------------------------- M0 probe
@router.get("/api/mp/probe")
async def mp_probe(request: Request) -> PlainTextResponse:
    """浏览器打开即可运行的 M0 数据源探测（?token=<ADMIN_TOKEN>）。

    可选参数：mp=MP_WXS_xxx、pages=1..5、delay=0.5..5、keyword=..、skip_search=1。
    """
    if not _admin_ok(request):
        return PlainTextResponse("403 未授权：需要 ?token=<ADMIN_TOKEN> 或 X-Admin-Token 头\n", status_code=403)
    params = request.query_params
    try:
        pages = max(1, min(5, int(params.get("pages") or 1)))
    except ValueError:
        pages = 1
    try:
        delay = max(0.5, min(5.0, float(params.get("delay") or 2.0)))
    except ValueError:
        delay = 2.0
    lines = await run_probe(
        mp_id=(params.get("mp") or "").strip(),
        pages=pages,
        delay=delay,
        keyword=(params.get("keyword") or "中国新闻网").strip(),
        skip_search=params.get("skip_search") in ("1", "true", "yes"),
    )
    return PlainTextResponse("\n".join(lines) + "\n")


# ------------------------------------------------------------ wx channel admin
@router.get("/api/mp/wx")
async def mp_wx_status() -> JSONResponse:
    try:
        return _ok(get_mp_service().wx_status())
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.post("/api/mp/wx")
async def mp_wx_save(request: Request) -> JSONResponse:
    denied = _require_admin(request)
    if denied:
        return denied
    try:
        body = await request.json()
    except Exception:  # noqa: BLE001
        return _fail("参数错误", status=400, code=400)
    try:
        return _ok(get_mp_service().wx_save(str(body.get("cookie") or ""), str(body.get("token") or "")))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.post("/api/mp/wx_backfill")
async def mp_wx_backfill(request: Request) -> JSONResponse:
    """历史回补：公众平台接口慢速翻页补某号往期文章（只入列表，不抓正文）。"""
    denied = _require_admin(request)
    if denied:
        return denied
    try:
        body = await request.json()
    except Exception:  # noqa: BLE001
        return _fail("参数错误", status=400, code=400)
    mp_id = str(body.get("mp_id") or "")
    try:
        pages = int(body.get("pages") or 1)
    except (TypeError, ValueError):
        pages = 1
    try:
        return _ok(await get_mp_service().wx_backfill(mp_id=mp_id, pages=pages))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


# ----------------------------------------------------------------- admin page
_ADMIN_HTML = """<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8"/>
<meta name="viewport" content="width=device-width,initial-scale=1"/>
<title>公众号管理 · Metalio</title>
<style>
 body{font-family:-apple-system,BlinkMacSystemFont,"Segoe UI","PingFang SC",sans-serif;max-width:860px;margin:0 auto;padding:20px;color:#222;background:#fafafa}
 h1{font-size:20px;margin:0 0 6px}
 .sub{color:#666;font-size:13px;margin-bottom:16px;line-height:1.6}
 .row{display:flex;gap:8px;margin-bottom:12px;flex-wrap:wrap}
 input[type=password]{flex:1;min-width:200px;padding:8px 10px;border:1px solid #ccc;border-radius:6px}
 button{padding:8px 14px;border:0;border-radius:6px;background:#2563eb;color:#fff;cursor:pointer;font-size:13px}
 button.ghost{background:#e5e7eb;color:#222}
 button:disabled{opacity:.5;cursor:not-allowed}
 .card{background:#fff;border:1px solid #e5e7eb;border-radius:10px;padding:14px;margin-bottom:12px}
 .muted{color:#888;font-size:12px}
 .acct{display:flex;justify-content:space-between;align-items:center;padding:8px 0;border-bottom:1px dashed #eee}
 .acct:last-child{border-bottom:0}
 .name{font-size:14px;font-weight:600}
 .err{color:#b91c1c;font-size:12px;margin-top:4px}
 .pill{display:inline-block;padding:1px 8px;border-radius:99px;font-size:12px;background:#eef2ff;color:#3730a3;margin-left:6px}
 pre{white-space:pre-wrap;word-break:break-all;font-size:12px;color:#444}
 textarea{width:100%;box-sizing:border-box;padding:8px 10px;border:1px solid #ccc;border-radius:6px;font-size:12px;font-family:inherit}
</style></head><body>
<h1>公众号（微信读书关注即订阅）</h1>
<p class="sub">在微信读书 App 里搜索并「加入书架」一个公众号后，它会出现在这里并自动同步往期文章。
设备端接口：<code>/api/mp/accounts</code>、<code>/api/mp/accounts/{mp_id}/articles</code>、<code>/api/mp/articles/{id}</code>。管理操作需要 ADMIN_TOKEN。</p>
<div class="row">
  <input id="token" type="password" placeholder="ADMIN_TOKEN / WEREAD_ADMIN_TOKEN"/>
  <button onclick="saveToken()">保存令牌</button>
  <button class="ghost" onclick="load()">刷新</button>
</div>
<div class="card" id="status">加载中…</div>
<div class="row">
  <button onclick="sync()">立即同步</button>
  <button class="ghost" onclick="clearCache()">清空 NAS 缓存</button>
</div>
<div class="card" id="accounts"></div>
<div class="card">
  <div class="name">公众平台通道（备用列表 + 历史回补）</div>
  <div class="muted" style="margin:4px 0 8px">登录 mp.weixin.qq.com 公众号后台 → 地址栏复制 URL 里的 token 数字 → F12 → Network → 刷新 → 点第一条请求 → 复制完整 Cookie 粘贴到这里。列表接口频控（200013）一般 1 小时恢复；正文走文章公开页，不消耗微信读书额度。</div>
  <div class="row"><input id="wxtoken" style="flex:1;min-width:140px;padding:8px 10px;border:1px solid #ccc;border-radius:6px" placeholder="token（URL 里 token= 后面的数字）"/><span id="wxstate" class="muted" style="align-self:center"></span></div>
  <textarea id="wxcookie" rows="3" placeholder="完整 Cookie（一整行，含 slave_sid 等）"></textarea>
  <div class="row" style="margin-top:8px"><button onclick="saveWx()">保存公众平台凭据</button></div>
</div>
<div class="card" id="msg" style="display:none"></div>
<script>
const $ = id => document.getElementById(id);
const token = () => $('token').value.trim();
function saveToken(){ sessionStorage.setItem('mp_token', token()); load(); }
function headers(){ return {'Content-Type':'application/json','X-Admin-Token':token()}; }
function fmt(ts){ if(!ts) return '-'; const d=new Date(ts*1000); return d.toLocaleString('zh-CN',{hour12:false}); }
function msg(text){ const el=$('msg'); el.style.display='block'; el.innerHTML=text; }
async function api(path, opts){ const res = await fetch(path, opts); const text = await res.text(); let data; try{ data=JSON.parse(text);}catch(e){ data={code:res.status,msg:text}; } if(!res.ok||data.code) throw new Error(data.msg||('HTTP '+res.status)); return data.data; }
async function load(){
  try{
    const st = await api('/api/mp/status');
    $('status').innerHTML = '状态：登录 '+(st.logged_in?'正常':'未登录')+' ｜启用 '+(st.enabled?'是':'否')+' ｜公众号 '+st.accounts+' 个 ｜同步中 '+(st.syncing?'是':'否')+' ｜上次同步 '+fmt(st.last_sync_at)+(st.cooldown_until?' ｜<b>风控冷却至 '+fmt(st.cooldown_until)+'</b>':'')+(st.last_error?'<div class="err">'+st.last_error+'</div>':'');
    const accs = (await api('/api/mp/accounts')).accounts || [];
    if(!accs.length){ $('accounts').innerHTML = '<div class="muted">还没有关注的公众号。在微信读书 App 里搜索并加入书架后点「立即同步」。</div>'; return; }
    $('accounts').innerHTML = accs.map(a => `<div class="acct">
      <div><div class="name">${esc(a.name)} <span class="pill">${a.subscribed?'已关注':'已取消'}</span>${a.enabled?'':'<span class="pill">已停用</span>'}</div>
      <div class="muted">${a.article_count} 篇 ｜最近 ${a.last_article_title?esc(a.last_article_title.slice(0,28)):'-'} ｜同步于 ${fmt(a.last_sync_at)}</div>
      ${a.last_error?'<div class="err">'+esc(a.last_error)+'</div>':''}</div>
      <div><button class="ghost" onclick="toggle('${a.mp_id}',${!a.enabled})">${a.enabled?'停用':'启用'}</button></div>
    </div>`).join('');
  }catch(e){ $('status').innerHTML = '<div class="err">加载失败：'+esc(e.message)+'</div>'; }
}
function esc(s){ return String(s||'').replace(/[&<>"']/g, c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c])); }
async function sync(){ try{ const r = await api('/api/mp/sync',{method:'POST',headers:headers()}); msg('已开始同步'+(r.syncing?'（后台进行中）':'')); setTimeout(load,4000); }catch(e){ msg('<span style="color:#b91c1c">同步失败：'+esc(e.message)+'</span>'); } }
async function clearCache(){ if(!confirm('清空正文、图片与头像缓存？（不会删除已同步的文章列表）')) return; try{ const r=await api('/api/mp/cache',{method:'DELETE',headers:headers()}); msg('已清理 '+r.files+' 个文件，'+(r.bytes/1048576).toFixed(1)+' MB'); }catch(e){ msg('<span style="color:#b91c1c">清理失败：'+esc(e.message)+'</span>'); } }
async function toggle(id, enabled){ try{ await api('/api/mp/accounts/'+id,{method:'POST',headers:headers(),body:JSON.stringify({enabled})}); load(); }catch(e){ msg('<span style="color:#b91c1c">'+esc(e.message)+'</span>'); } }
async function loadWx(){
  try{
    const w = await api('/api/mp/wx');
    $('wxstate').textContent = w.configured ? '已配置' + (w.freq_until ? (' ｜频控至 ' + fmt(w.freq_until)) : '') : '未配置';
  }catch(e){ $('wxstate').textContent = ''; }
}
async function saveWx(){
  try{
    const w = await api('/api/mp/wx',{method:'POST',headers:headers(),body:JSON.stringify({cookie:$('wxcookie').value.trim(),token:$('wxtoken').value.trim()})});
    msg('公众平台通道已保存'+(w.configured?'':'（Cookie/token 不完整，通道未生效）')); loadWx();
  }catch(e){ msg('<span style="color:#b91c1c">保存失败：'+esc(e.message)+'</span>'); }
}
$('token').value = sessionStorage.getItem('mp_token') || '';
if($('token').value){ load(); } else { $('status').innerHTML='请输入管理员令牌。'; }
loadWx();
</script></body></html>"""


@router.get("/mp", response_class=HTMLResponse)
async def mp_admin_page() -> HTMLResponse:
    return HTMLResponse(_ADMIN_HTML)

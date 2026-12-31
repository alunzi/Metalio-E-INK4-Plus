"""HTTP routes for WeRead: /api/weread/* and the /weread admin page."""
from __future__ import annotations

import hmac
import io
import logging
import wave
from pathlib import Path

from fastapi import APIRouter, Request
from fastapi.responses import FileResponse, HTMLResponse, JSONResponse, Response, StreamingResponse

from ..config import get_settings
from ..services import get_services
from .client import WeReadError, WeReadSessionExpired, WeReadUnavailable, check_book_id
from .service import MOBILE_TOKEN_TTL_S, WereadNotLoggedIn, get_weread_service

logger = logging.getLogger(__name__)
router = APIRouter()


def _ok(data=None) -> JSONResponse:
    return JSONResponse({"code": 0, "msg": "", "data": data if data is not None else {}})


def _fail(msg: str, status: int = 400, code: int | None = None, **extra) -> JSONResponse:
    return JSONResponse({"code": code if code is not None else status, "msg": msg, **extra}, status_code=status)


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
    return _fail("管理员令牌错误", status=403)


def _handle_error(exc: Exception) -> JSONResponse:
    if isinstance(exc, (WereadNotLoggedIn, WeReadSessionExpired)):
        return _fail("微信读书未登录或登录已失效，请重新扫码", status=401, logged_in=False)
    if isinstance(exc, WeReadUnavailable):
        return _fail(str(exc), status=409, unavailable=True)
    if isinstance(exc, WeReadError):
        return _fail(str(exc), status=502)
    if isinstance(exc, FileNotFoundError):
        return _fail("文件不存在", status=404)
    logger.exception("weread unexpected error")
    return _fail("微信读书服务内部错误", status=500)


async def _read_json(request: Request) -> dict:
    try:
        data = await request.json()
    except Exception:
        return {}
    return data if isinstance(data, dict) else {}


# ----------------------------------------------------------------------- status
@router.get("/api/weread/status")
async def weread_status() -> JSONResponse:
    return _ok(get_weread_service().status())


# ------------------------------------------------------------------------ login
@router.post("/api/weread/login/qr")
async def weread_login_qr() -> JSONResponse:
    service = get_weread_service()
    try:
        return _ok(await service.login_start())
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.get("/api/weread/login/qr/{uid}")
async def weread_login_poll(uid: str) -> JSONResponse:
    service = get_weread_service()
    try:
        return _ok(await service.login_poll(uid))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.post("/api/weread/logout")
async def weread_logout(request: Request) -> JSONResponse:
    denied = _require_admin(request)
    if denied is not None:
        return denied
    return _ok(await get_weread_service().logout())


@router.post("/api/weread/session")
async def weread_import_session(request: Request) -> JSONResponse:
    denied = _require_admin(request)
    if denied is not None:
        return denied
    body = await _read_json(request)
    cookie = str(body.get("cookie") or body.get("cookies") or "").strip()
    try:
        return _ok(await get_weread_service().import_cookie(cookie))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


# ------------------------------------------------------------------------ shelf
@router.get("/api/weread/shelf")
async def weread_shelf(refresh: str = "") -> JSONResponse:
    service = get_weread_service()
    force = str(refresh).lower() in ("1", "true", "yes")
    try:
        return _ok(await service.get_shelf(refresh=force))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.get("/api/weread/books/{book_id}/detail")
async def weread_detail(book_id: str) -> JSONResponse:
    try:
        return _ok(await get_weread_service().get_detail(book_id))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.get("/api/weread/books/{book_id}/status")
async def weread_book_status(book_id: str) -> JSONResponse:
    try:
        return _ok(get_weread_service().get_book_status(check_book_id(book_id)))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.post("/api/weread/books/{book_id}/prepare")
async def weread_prepare(book_id: str, request: Request) -> JSONResponse:
    body = await _read_json(request)
    force = bool(body.get("force"))
    try:
        return _ok(await get_weread_service().request_prepare(book_id, force=force))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.get("/api/weread/store/channels")
async def weread_store_channels() -> JSONResponse:
    try:
        return _ok(get_weread_service().store_channels())
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.get("/api/weread/search/hot")
async def weread_store_hot() -> JSONResponse:
    try:
        return _ok(await get_weread_service().store_hot_words())
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.post("/api/weread/shelf/books")
async def weread_shelf_add(request: Request) -> JSONResponse:
    body = await _read_json(request)
    book_id = str(body.get("book_id") or body.get("bookId") or "").strip()
    if not book_id:
        return _fail("缺少 book_id", status=400)
    try:
        return _ok(await get_weread_service().add_to_shelf(book_id))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


def _wav_pcm16(body: bytes) -> bytes:
    with wave.open(io.BytesIO(body), "rb") as wf:
        if wf.getnchannels() != 1 or wf.getsampwidth() != 2 or wf.getframerate() != 16000:
            raise ValueError("unsupported wav")
        return wf.readframes(wf.getnframes())


@router.post("/api/weread/search/voice")
async def weread_search_voice(request: Request) -> JSONResponse:
    """设备端语音搜书：16k 单声道 WAV -> ASR -> 官方搜索。"""
    body = await request.body()
    if len(body) > 2 * 1024 * 1024:
        return _fail("录音过长", status=400)
    try:
        pcm = _wav_pcm16(body)
    except Exception:  # noqa: BLE001
        return _fail("没听清，请再说一次", status=400)
    if len(pcm) < 16000 * 2 * 3 // 10:
        return _fail("说话时间太短，请再说一次", status=400)
    try:
        text = (await get_services().asr.transcribe(pcm)).strip()
    except Exception:  # noqa: BLE001
        logger.exception("weread voice search asr failed")
        return _fail("语音识别暂时不可用，请稍后再试", status=502)
    if not text:
        return _fail("没听清，请再说一次", status=400)
    try:
        data = await get_weread_service().store_search(text[:60])
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    return _ok({"keyword": text[:60], **data})


@router.post("/api/weread/search/qr")
async def weread_search_qr(request: Request) -> JSONResponse:
    service = get_weread_service()
    token = service.issue_mobile_token()
    settings = get_settings()
    base = (settings.public_base_url or "").rstrip("/")
    if not base or "example.com" in base:
        base = str(request.base_url).rstrip("/")
    return _ok({"url": f"{base}/weread/m?t={token}", "token": token, "expires_in": MOBILE_TOKEN_TTL_S})


@router.get("/api/weread/m/search")
async def weread_mobile_search(t: str = "", q: str = "") -> JSONResponse:
    service = get_weread_service()
    if not service.mobile_token_valid(t):
        return _fail("二维码已过期，请在设备上重新打开", status=410)
    try:
        return _ok(await service.mobile_search(t, q))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.post("/api/weread/m/shelf")
async def weread_mobile_shelf(request: Request, t: str = "") -> JSONResponse:
    service = get_weread_service()
    if not service.mobile_token_valid(t):
        return _fail("二维码已过期，请在设备上重新打开", status=410)
    body = await _read_json(request)
    book_id = str(body.get("book_id") or "").strip()
    if not book_id:
        return _fail("缺少 book_id", status=400)
    try:
        return _ok(await service.mobile_add_to_shelf(t, book_id))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.get("/api/weread/store/list")
async def weread_store_list(channel: str = "all", max_index: int = 0) -> JSONResponse:
    try:
        return _ok(await get_weread_service().store_list(channel, max_index))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.get("/api/weread/search")
async def weread_store_search(q: str = "") -> JSONResponse:
    try:
        return _ok(await get_weread_service().store_search(q))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.post("/api/weread/books/{book_id}/pause")
async def weread_pause(book_id: str) -> JSONResponse:
    try:
        return _ok(get_weread_service().pause_book(check_book_id(book_id)))
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


def _range_stream(path: Path, start: int, end: int):
    with open(path, "rb") as fh:
        fh.seek(start)
        remaining = end - start + 1
        while remaining > 0:
            chunk = fh.read(min(64 * 1024, remaining))
            if not chunk:
                break
            remaining -= len(chunk)
            yield chunk


@router.get("/api/weread/books/{book_id}/file")
async def weread_book_file(book_id: str, request: Request) -> Response:
    service = get_weread_service()
    try:
        path = service.book_file(book_id)
    except FileNotFoundError:
        status = service.get_book_status(book_id)
        return JSONResponse(
            {"code": 404, "msg": "书籍尚未准备完成", "data": status},
            status_code=409 if status.get("state") in ("queued", "preparing") else 404,
        )
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    size = path.stat().st_size
    range_header = request.headers.get("range") or ""
    if range_header.startswith("bytes="):
        spec = range_header[6:].split(",", 1)[0].strip()
        try:
            if spec.startswith("-"):
                length = int(spec[1:])
                start = max(0, size - length)
                end = size - 1
            else:
                parts = spec.split("-", 1)
                start = int(parts[0])
                end = int(parts[1]) if len(parts) > 1 and parts[1] else size - 1
            end = min(end, size - 1)
            if start < 0 or start > end or start >= size:
                raise ValueError("bad range")
        except (ValueError, IndexError):
            return Response(status_code=416, headers={"Content-Range": f"bytes */{size}"})
        headers = {
            "Content-Range": f"bytes {start}-{end}/{size}",
            "Accept-Ranges": "bytes",
            "Content-Length": str(end - start + 1),
            "Content-Disposition": f'attachment; filename="{book_id}.epub"',
        }
        return StreamingResponse(
            _range_stream(path, start, end), status_code=206, media_type="application/epub+zip", headers=headers
        )
    return FileResponse(
        path,
        media_type="application/epub+zip",
        filename=f"{book_id}.epub",
        headers={"Accept-Ranges": "bytes"},
    )


@router.get("/api/weread/books/{book_id}/cover")
async def weread_book_cover(book_id: str) -> Response:
    service = get_weread_service()
    try:
        path = await service.ensure_cover(book_id)
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)
    media = "image/png" if path.suffix.lower() == ".png" else "image/jpeg"
    return FileResponse(path, media_type=media)


# ------------------------------------------------------------------------ cache
@router.delete("/api/weread/books/{book_id}/cache")
async def weread_remove_book_cache(book_id: str, request: Request) -> JSONResponse:
    denied = _require_admin(request)
    if denied is not None:
        return denied
    try:
        existed = await get_weread_service().remove_book_cache(book_id)
        return _ok({"removed": existed})
    except Exception as exc:  # noqa: BLE001
        return _handle_error(exc)


@router.get("/api/weread/cache")
async def weread_cache_info(request: Request) -> JSONResponse:
    denied = _require_admin(request)
    if denied is not None:
        return denied
    service = get_weread_service()
    return _ok({**service.cache_info(), "prepared": service.list_prepared()})


@router.delete("/api/weread/cache")
async def weread_clear_cache(request: Request) -> JSONResponse:
    denied = _require_admin(request)
    if denied is not None:
        return denied
    return _ok(await get_weread_service().clear_cache(include_covers=True))


# ------------------------------------------------------------------ admin page
_ADMIN_HTML = """<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>微信读书 · NAS 管理</title>
<style>
body{margin:0;background:#f5f4ef;color:#171714;font:14px/1.6 -apple-system,"PingFang SC","Microsoft YaHei",sans-serif}
.wrap{max-width:820px;margin:0 auto;padding:26px 18px 60px}
h1{font-size:21px;margin:0 0 4px}p.sub{color:#666;margin:0 0 20px}
.card{background:#fff;border:1px solid #dedbd3;border-radius:14px;padding:16px 18px;margin-bottom:16px}
.card h2{font-size:15px;margin:0 0 10px}
.row{display:flex;gap:10px;flex-wrap:wrap;align-items:center}
input[type=text],input[type=password]{flex:1;min-width:200px;height:38px;border:1px solid #cfccc4;border-radius:9px;padding:0 12px;font:inherit}
button{height:38px;padding:0 16px;border-radius:9px;border:1px solid #171714;background:#171714;color:#fff;font:inherit;cursor:pointer}
button.ghost{background:#fff;color:#171714}
button:disabled{opacity:.45;cursor:default}
pre{background:#f0efe9;border-radius:9px;padding:12px;overflow:auto;font-size:12.5px;margin:10px 0 0;white-space:pre-wrap;word-break:break-all}
.qr{font-size:12.5px;color:#555;word-break:break-all}
.ok{color:#116149}.err{color:#a4262c}
small{color:#777}
</style></head><body><div class="wrap">
<h1>微信读书 · NAS 管理</h1>
<p class="sub">登录态、书架与缓存都由网关管理；设备只拉取现成数据。管理接口需要 ADMIN_TOKEN。</p>

<div class="card">
  <h2>管理员令牌</h2>
  <div class="row"><input id="token" type="password" placeholder="ADMIN_TOKEN / WEREAD_ADMIN_TOKEN">
  <button onclick="saveToken()">保存</button><button class="ghost" onclick="refresh()">刷新状态</button></div>
  <pre id="status">请先填写令牌并刷新</pre>
</div>

<div class="card">
  <h2>扫码登录</h2>
  <div class="row"><button onclick="startLogin()">生成登录二维码</button>
  <button class="ghost" onclick="pollLogin()">查询登录状态</button>
  <button class="ghost" onclick="logout()">退出登录</button></div>
  <p class="qr" id="qrline">生成后可用链接在微信中打开，或在设备端「微信读书」Tab 中扫码登录。</p>
  <pre id="loginbox"></pre>
</div>

<div class="card">
  <h2>已准备书籍缓存</h2>
  <div class="row"><button class="ghost" onclick="loadCache()">刷新缓存</button>
  <button class="ghost" onclick="clearCache()">清空 EPUB / 封面缓存</button></div>
  <pre id="cachebox"></pre>
</div>

<div class="card">
  <h2>粘贴 Cookie（备用登录方式）</h2>
  <p class="qr">在已登录微信读书的浏览器中复制 weread.qq.com 的 Cookie（需包含 wr_vid、wr_skey、wr_rt）。</p>
  <div class="row"><input id="cookie" type="text" placeholder="wr_vid=...; wr_skey=...; wr_rt=...">
  <button onclick="importCookie()">导入并验证</button></div>
  <pre id="cookiebox"></pre>
</div>
</div>
<script>
let pendingUid = '';
const $ = id => document.getElementById(id);
function token(){ return $('token').value.trim(); }
function saveToken(){ sessionStorage.setItem('wr_token', token()); refresh(); }
async function api(method, path, body){
  const res = await fetch(path, {method, headers:{'Content-Type':'application/json','X-Admin-Token':token()}, body: body ? JSON.stringify(body) : undefined});
  let data = {}; try { data = await res.json(); } catch(e){}
  if(!res.ok) throw new Error((data && data.msg) || ('HTTP ' + res.status));
  return data.data;
}
async function refresh(){
  try { const d = await api('GET','/api/weread/status'); $('status').textContent = JSON.stringify(d,null,2); }
  catch(e){ $('status').innerHTML = '<span class="err">' + e.message + '</span>'; }
}
async function startLogin(){
  try { const d = await api('POST','/api/weread/login/qr',{}); pendingUid = d.uid; $('loginbox').textContent = JSON.stringify(d,null,2);
    $('qrline').innerHTML = '二维码内容链接：<b>' + d.qr_url + '</b>（用手机微信扫码登录；或在设备端展示此二维码）'; }
  catch(e){ $('loginbox').innerHTML = '<span class="err">' + e.message + '</span>'; }
}
async function pollLogin(){
  if(!pendingUid){ $('loginbox').textContent = '请先生成登录二维码'; return; }
  try { const d = await api('GET','/api/weread/login/qr/' + encodeURIComponent(pendingUid)); $('loginbox').textContent = JSON.stringify(d,null,2); if(d.state === 'confirmed') refresh(); }
  catch(e){ $('loginbox').innerHTML = '<span class="err">' + e.message + '</span>'; }
}
async function logout(){
  if(!confirm('退出并清理 NAS 侧书架/缓存？')) return;
  try { $('loginbox').textContent = JSON.stringify(await api('POST','/api/weread/logout',{}),null,2); refresh(); }
  catch(e){ $('loginbox').innerHTML = '<span class="err">' + e.message + '</span>'; }
}
async function importCookie(){
  try { $('cookiebox').textContent = JSON.stringify(await api('POST','/api/weread/session',{cookie:$('cookie').value}),null,2); refresh(); }
  catch(e){ $('cookiebox').innerHTML = '<span class="err">' + e.message + '</span>'; }
}
async function loadCache(){
  try { $('cachebox').textContent = JSON.stringify(await api('GET','/api/weread/cache'),null,2); }
  catch(e){ $('cachebox').innerHTML = '<span class="err">' + e.message + '</span>'; }
}
async function clearCache(){
  if(!confirm('清空 NAS 侧已准备的 EPUB 与封面缓存？设备 SD 卡上的书不受影响。')) return;
  try { $('cachebox').textContent = JSON.stringify(await api('DELETE','/api/weread/cache'),null,2); refresh(); }
  catch(e){ $('cachebox').innerHTML = '<span class="err">' + e.message + '</span>'; }
}
$('token').value = sessionStorage.getItem('wr_token') || '';
if(token()) refresh();
</script></body></html>
"""


@router.get("/weread", response_class=HTMLResponse)
async def weread_admin_page() -> HTMLResponse:
    return HTMLResponse(_ADMIN_HTML)


_MOBILE_HTML = """<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<title>微信读书 · 手机搜书</title>
<style>
:root{--ink:#141412;--sub:#5c5b55;--line:#e4e2dc;--bg:#f6f5f1}
*{box-sizing:border-box}
body{margin:0;background:#fff;color:var(--ink);font:15px/1.5 -apple-system,BlinkMacSystemFont,"PingFang SC","Microsoft YaHei",sans-serif}
.wrap{max-width:560px;margin:0 auto;padding:18px 16px 60px}
h1{font-size:22px;margin:6px 0 2px}
.sub{color:var(--sub);font-size:13px;margin:0 0 16px}
.bar{position:sticky;top:0;background:#fff;padding:8px 0 12px;border-bottom:1px solid var(--line);z-index:2}
.bar input{width:100%;height:44px;border:1.5px solid var(--ink);border-radius:13px;padding:0 14px;font:inherit;outline:none}
.bar button{height:44px;padding:0 18px;border-radius:13px;border:1.5px solid var(--ink);background:var(--ink);color:#fff;font:inherit;font-weight:600;white-space:nowrap}
.searchrow{display:flex;gap:8px}
.hot{display:flex;flex-wrap:wrap;gap:8px;margin:14px 0 4px}
.hot span{padding:5px 12px;border:1px solid #d5d3cc;border-radius:999px;font-size:13px;color:var(--ink)}
.book{display:flex;gap:14px;padding:14px 0;border-bottom:1px solid var(--line)}
.cover{width:64px;height:90px;flex:none;border:1.5px solid var(--ink);border-radius:8px;overflow:hidden;background:#f2f1ed}
.cover img{width:100%;height:100%;object-fit:cover;display:block}
.info{flex:1;min-width:0}
.t{font-size:17px;font-weight:600;line-height:1.3;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.a{font-size:13px;color:var(--sub);margin-top:3px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.d{font-size:13px;color:var(--sub);margin-top:5px;display:-webkit-box;-webkit-line-clamp:2;-webkit-box-orient:vertical;overflow:hidden}
.actions{display:flex;align-items:center;gap:8px;margin-top:8px}
.btn{height:32px;padding:0 14px;border-radius:9px;border:1.5px solid var(--ink);background:#fff;color:var(--ink);font-size:13px;font-weight:600}
.btn.inv{background:var(--ink);color:#fff}
.btn.done{background:#eceae4;border-color:#c9c7c0;color:var(--sub)}
.tag{font-size:12px;color:var(--sub)}
.empty,.err{padding:28px 0;text-align:center;color:var(--sub);font-size:14px}
.err{color:#a4262c}
.spin{opacity:.5}
</style></head><body><div class="wrap">
<h1>微信读书</h1>
<p class="sub">在手机上搜索并加入书架，回到设备「微信读书」Tab 点「同步」即可看到。</p>
<div class="bar">
  <div class="searchrow"><input id="q" placeholder="搜索书名 / 作者" autocomplete="off">
  <button onclick="doSearch()">搜索</button></div>
  <div class="hot" id="hot"></div>
</div>
<div id="list"><div class="empty">输入书名或作者开始搜索</div></div>
</div>
<script>
const t = new URLSearchParams(location.search).get('t') || '';
const $ = id => document.getElementById(id);
const esc = s => String(s == null ? '' : s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
async function api(path, opts){
  const res = await fetch(path, opts);
  let data = {}; try { data = await res.json(); } catch(e){}
  if(!res.ok || (data && data.code)) throw new Error((data && data.msg) || ('HTTP ' + res.status));
  return data.data;
}
async function loadHot(){
  try {
    const d = await api('/api/weread/search/hot');
    $('hot').innerHTML = (d.words || []).map(w => '<span onclick="pick(\\'' + w.replace(/'/g,"\\\\'") + '\\')">' + esc(w) + '</span>').join('');
  } catch(e){}
}
function pick(w){ $('q').value = w; doSearch(); }
async function doSearch(){
  const q = $('q').value.trim();
  if(!q) return;
  $('list').innerHTML = '<div class="empty spin">正在搜索…</div>';
  try {
    const d = await api('/api/weread/m/search?t=' + encodeURIComponent(t) + '&q=' + encodeURIComponent(q));
    const books = d.books || [];
    if(!books.length){ $('list').innerHTML = '<div class="empty">没有找到相关书籍</div>'; return; }
    $('list').innerHTML = books.map(renderBook).join('');
  } catch(e){ $('list').innerHTML = '<div class="err">' + esc(e.message) + '</div>'; }
}
function renderBook(b){
  const cover = '/api/weread/books/' + encodeURIComponent(b.book_id) + '/cover';
  const btn = b.in_shelf ? '<span class="btn done">已在书架</span>' : '<button class="btn inv" onclick="addBook(this, \\'' + esc(b.book_id) + '\\')">加入书架</button>';
  return '<div class="book"><div class="cover"><img loading="lazy" src="' + cover + '" alt=""></div>' +
    '<div class="info"><div class="t">' + esc(b.title) + '</div><div class="a">' + esc(b.author || '') + (b.category ? ' · ' + esc(b.category) : '') + '</div>' +
    '<div class="d">' + esc(b.intro || '') + '</div><div class="actions">' + btn + (b.rating ? '<span class="tag">推荐值 ' + Math.round(b.rating / 10) + '%</span>' : '') + '</div></div></div>';
}
async function addBook(el, bookId){
  el.disabled = true; el.textContent = '加入中…';
  try {
    await api('/api/weread/m/shelf?t=' + encodeURIComponent(t), {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify({book_id: bookId})});
    el.className = 'btn done'; el.textContent = '已加入书架';
  } catch(e){ el.disabled = false; el.textContent = '重试'; alert(e.message); }
}
$('q').addEventListener('keydown', e => { if(e.key === 'Enter') doSearch(); });
loadHot();
</script></body></html>"""


@router.get("/weread/m", response_class=HTMLResponse)
async def weread_mobile_page() -> HTMLResponse:
    return HTMLResponse(_MOBILE_HTML)

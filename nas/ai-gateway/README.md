# Metalio AI Gateway（N0–N2）

自建 AI 后端，部署在飞牛 NAS。设备只做终端（采音、播放、显示 A2UI、上传文件），能力全部在网关侧实现并可扩展。

已实现链路：

| 阶段 | 内容 |
|---|---|
| N0 语音问答 | `POST /config` 下发 WebSocket 配置；`WSS /ws` 兼容固件协议 v1（hello / listen / 裸 Opus 帧 / stt / tts / abort）；流式 ASR → LLM（可调工具）→ 逐句 TTS（edge-tts）→ 一轮回答聚合为单条 `Bubble` 气泡（用户右黑底 / AI 左描边） + 工具结果 `ResultCard` |
| N1 待办 | `/api/checklist/items` 完整 CRUD（符合固件字段约束）+ LLM 工具 add/list/complete/delete；固件端每轮回答结束与进入待办页自动刷新缓存 |
| 今日头条联动 | 语音助手内置 `search_news` / `get_news_article` 工具，查 NAS 今日头条当日索引与文章正文（`NEWS_API_BASE`，默认 `https://news.kiazoldyck.site:56667`），可回答“今天/最近有什么新闻/美伊局势”等时事问题 |
| N2 录音纪要 | 分片断点上传 `POST /api/files/upload/init` → `PUT .../{id}?offset=` → `POST .../complete`；**边录边传**：`stream="pcm16"` 时录音中连续上传 16k PCM，按静音边界分窗实时转写（`data.live` 返回进度与片段），`complete` 封装 WAV 后只补转尾部；后台任务转写（faster-whisper）→ `transcript` 文档 + LLM `minutes` 纪要文档（可导出 md/txt/docx） |
| 终端文件框架 | 设备文件按开放的 `kind`（recording/note/screenshot/…）登记，AI 通过 `list_device_files` / `get_device_file` 读取；后续新终端功能只要上传文件即可被 AI 使用 |
| 工具框架 | `ToolSpec` 统一描述：JSON schema、`risk`（read/write/dangerous）、`confirm`（auto/screen/voice），执行写审计表。打印、智能家居等新能力按同一方式注册 |

未包含（后续阶段）：设备端录音 UI / 自动上传（N2 固件侧）、打印（N3）、Home Assistant（N4）。

## 目录

```
nas/ai-gateway/
├── app/
│   ├── main.py            FastAPI 入口（lifespan：建库、启动任务队列、ASR 预热）
│   ├── config.py          环境变量
│   ├── routers.py         /config /api/checklist /api/files /api/documents /api/tasks
│   ├── ws_router.py       /ws 语音通道（VoiceSession + 协议状态机）
│   ├── dialog.py          对话引擎：LLM 流式 + 工具循环 + 分句 + TTS 管线 + 历史
│   ├── llm.py             OpenAI 兼容流式（DeepSeek）+ JSON 模式 + mock
│   ├── asr.py             faster_whisper（本地 CPU）/ openai 兼容 / mock
│   ├── tts.py             edge-tts / openai 兼容 / mock（输出 16k 单声道 PCM）
│   ├── audio.py           PyAV 实现 Opus 解码/编码（60ms 帧）、转码、WAV 读写
│   ├── a2ui.py            A2UI updateComponents 构造（纯文本会被固件丢弃）
│   ├── checklist.py       待办存储与口语日期/时间归一化
│   ├── devices.py         设备登记、设备设置、终端文件登记表
│   ├── documents.py       统一 Document 模型 + md/txt/docx 渲染
│   ├── live.py            边录边传会话：PCM 分窗静音切分 + 增量转写
│   ├── recordings.py      录音任务：WAV → 转写文档 → 纪要文档（优先复用实时转写，只补尾部）
│   ├── archive.py         NAS 可读归档：录音/转写/纪要 → ARCHIVE_DIR 日期目录
│   ├── jobs.py            SQLite 持久化后台任务队列（单 worker，重启续跑）
│   ├── tool_registry.py   工具卡注册表 + 审计
│   ├── builtin_tools.py   待办 / 设备文件 / 文档 工具
│   └── services.py        进程级单例装配
├── scripts/
│   ├── smoke_test.py      对运行中的网关做端到端验证（模拟设备）
│   └── test_dialog.py     不依赖网络/依赖包的逻辑测试（工具循环、待办、设备文件隔离）
├── Dockerfile / docker-compose.yml / requirements.txt / .env.example
```

## 部署（飞牛 NAS）

1. 上传目录到 NAS（如 `/vol1/1000/docker/ai-gateway`），准备 `.env`：

```bash
cp .env.example .env
# 必填：PUBLIC_BASE_URL=https://ai.<域名>:<NPM端口>
# 必填：WS_TOKEN=<随机长串>，例如 openssl rand -hex 24
# 必填：LLM_API_KEY=<DeepSeek Key>
# 可选：ALLOWED_DEVICE_IDS=<设备 MAC，逗号分隔>
# 归档：ARCHIVE_HOST_DIR=/vol1/1000/AI录音  （飞牛上存放录音+纪要的目录，容器内为 /app/archive）
```

2. 启动：

```bash
docker compose up -d --build
docker compose logs -f gateway
```

首次启动会按 `ASR_MODEL`（默认 `small`，CPU int8）下载 faster-whisper 模型到 `data/models/whisper`。国内网络已默认 `HF_ENDPOINT=https://hf-mirror.com`；下载失败时语音问答仍可用（ASR 启动会失败），但录音转写任务会报错，日志可查。

录音/会议转写相关调优项（都可选，默认已针对远场小声录音调整）：

- ASR 前会做峰值归一化（最多放大 16 倍）；VAD 阈值由 0.5 降到 0.35、静音切分缩短到 500 ms，避免远场小声被当成静音吞掉；
- `ASR_BEAM_SIZE`（默认 `3`）：解码束宽，调到 `5` 更准但 CPU 更慢；实时分窗转写每 26~30 s 一次，注意别让单窗转写超过窗口时长；
- `ASR_INITIAL_PROMPT`（默认 `以下是普通话语音转写，请输出简体中文。常见词：阅读器、墨水屏、待办、录音笔、电子书、会议纪要。`）：可补人名/产品名/专业术语提升专有名词识别，留空则不加提示；
- `ASR_MODEL`：默认 `small` 追求速度；会议纪要场景识别错字多时换成 `medium` 或 `large-v3-turbo`（准确率明显提升，CPU 时间约 2~4 倍），需删除 `data/models/whisper` 旧模型后重启或在容器内重新下载；
- 设备侧录音路径已加 80 Hz 高通、轻预加重与温和自动增益（只影响录音笔/语音待办，不影响语音助手）。

3. Nginx Proxy Manager：
   - Proxy Host：`ai.<域名>` → `http://192.168.31.118:8000`（与 NAS 同网段宿主机 IP）
   - 勾选 **Websocket Support**
   - SSL 用 DNS-01（Aliyun），与 news 共用一个高位端口
   - 只反代网关；HA / CUPS 等后续服务不要暴露到公网

4. 验证：

```bash
curl https://ai.<域名>:<端口>/health
python scripts/smoke_test.py --base https://ai.<域名>:<端口> --token <WS_TOKEN>
```

5. 设备：`main/infra/network/endpoints/cloudzao_endpoints.c` 已指向 `https://ai.kiazoldyck.site:56667`；如域名/端口不同改这两行后重新编译烧录：

```
python tools\firmware\build_board.py 470 --build-dir build\470-opt
python -m esptool --chip esp32s31 -p COM38 -b 921600 write_flash 0x80000 build\470-opt\Metalio-E-INK4-Plus.bin
```

验收：设备联网后进入「助手」页，按住说话松手，应看到靠右黑底用户气泡与靠左描边 AI 气泡（带头像）并听到语音；说「明天九点提醒我交电费」，回答下方出现待办结果卡，退出助手页进入待办页（或停留助手页等待自动刷新提示）可见新增待办。

## 协议与接口

### `POST /config`

请求头 `Device-Id`（MAC）、`Client-Id`；响应：

```json
{
  "websocket": { "url": "wss://ai.<域名>:<端口>/ws", "token": "<WS_TOKEN>", "version": 1 },
  "server_time": { "timestamp": 1798598852346 }
}
```

不返回 `activation`，设备直接就绪。`ALLOWED_DEVICE_IDS` 非空时校验 `Device-Id`。

### `WSS /ws`

握手头 `Authorization: Bearer <WS_TOKEN>`、`Device-Id`。10 秒内必须收到设备 `hello`，回 `hello`（`transport=websocket`，`audio_params` 16 kHz 单声道 Opus 60ms）。

- 设备 → 网关：`listen start/stop`、`abort`、二进制裸 Opus 帧
- 网关 → 设备：`stt`（A2UI Bubble role=user）、`tts start / sentence_start / stop`、二进制 Opus 帧
- 用户语音：`stt` 携带 `Bubble(role=user)`，不再带「你：」前缀
- 助手回答：逐句 `sentence_start`（不带 text，仅作语音节奏帧）后发该句 Opus 帧；整轮结束时、`tts stop` 之前下发一条 `sentence_start` 携带聚合后的 `Bubble(role=assistant)`（整轮文本一条气泡，不逐句刷屏），工具结果（如新增/完成待办）随后作为独立 `ResultCard` 消息下发
- 打断（新 `listen start` 或 `abort`）：取消当前 LLM 流与 TTS 发送
- 音频 < 0.3s：「没听清，请再说一次。」；ASR/LLM 异常：A2UI 错误提示，不静默

### 待办

- `GET /api/checklist/items` → `{"code":0,"msg":"","data":[{id,title,planDate,planTime,status}]}`
- `POST /api/checklist/items` `{title, planDate?, planTime?, status?}`（也接受口语 `明天`/`9点`）
- `POST /api/checklist/items/{id}/complete`、`POST /api/checklist/items/{id}/reopen`（取消完成）、`DELETE /api/checklist/items/{id}`
- `POST /api/checklist/voice`：设备「按住说话」上传 16k 单声道 WAV（≤2MB/约 10s，支持 chunked），ASR → LLM 提取 `{title, planDate, planTime}` → 写入待办，返回 `{code, msg, data:{text, item}}`；识别为空/过短返回 `code=1` 与可直接展示的 `msg`，不写库

### 设备文件（可扩展终端能力）

分片上传：

1. `POST /api/files/upload/init`，头 `X-Device-Id` 或 body `device_id`，body `{kind,name,size,sha256?,duration_ms?,meta?}` → `{upload_id, offset, chunk_size}`；边录边传加 `"stream":"pcm16"`（`size` 传 0，`PUT` 直接追加 s16le 16k 单声道 PCM）
2. `PUT /api/files/upload/{upload_id}?offset=<bytes>`，原始二进制分片（≤ 8MB，默认 1MB 一片，可断点续传）；`stream=pcm16` 时响应附带 `data.live={chars, processed_ms, tail, busy, error}`
3. `POST /api/files/upload/{upload_id}/complete` → 文件登记并返回 `{id, kind, ..., task_id?}`；`kind=recording` 自动创建转写任务（流式 PCM 会在此封装成标准 WAV，并把已转写内容交给任务复用）
   - `GET /api/files/upload/{upload_id}/status`：查询接收字节与实时转写进度
   - `DELETE /api/files/upload/{upload_id}`：放弃本次上传并清理会话（设备放弃录音时调用）
   - 自测：`scripts/test_live.py`（流式 72s PCM → 实时窗口转写 → complete 补尾部 → 任务复用）

其他：`GET /api/files?device_id=&kind=`、`GET /api/files/{id}`、`GET /api/files/{id}/download`、`DELETE /api/files/{id}`。

**扩展方式**：新终端功能（笔记、截图、导出文档…）只需以新的 `kind` 上传，AI 的 `list_device_files(kind=…)` / `get_device_file(id)` 即可读取；需要给模型新增语义化工具时在 `builtin_tools.py` 注册一个 `ToolSpec`。

### 任务与文档

- `GET /api/tasks?device_id=`、`GET /api/tasks/{id}` → `{status: queued|running|done|failed, progress, message, result}`；录音任务 `result` 含 `transcript_document_id`、`minutes_document_id`
- `GET /api/documents?device_id=&source=minutes|transcript`、`GET /api/documents/{id}`
- `GET /api/documents/{id}/export?format=md|txt|docx`
- `POST /api/documents` `{device_id?, source?, title, blocks:[{type: heading|paragraph|bullets|numbered,...}], meta?}`

Document 是统一产物模型：新闻、待办导出、纪要、转写都是 `{title, blocks[]}`，后续打印（N3）只需 `Document → PDF → IPP` 一个渲染器。

## 归档目录（飞牛上直接可看）

网关内部仍用 `DATA_DIR` 做不可读的 id 存储（SQLite、上传临时文件、下载接口），同时把用户会打开的东西复制到 `ARCHIVE_DIR`（compose 挂载自 `ARCHIVE_HOST_DIR`）：

```
<ARCHIVE_HOST_DIR>/                          容器内 /app/archive
├── recordings/
│   └── 2026/2026-12/                        按录音创建的年/月
│       └── 2026-12-30_1012_周会/               每条录音一个文件夹（日期_时间_原文件名，重名加 _2）
│           ├── 20261230_1012_项目周会.wav      原始录音（上传完成后立即归档，转写失败也能拿到）
│           ├── 转写全文.txt                     ASR 全文
│           ├── 会议纪要.md                      LLM 整理的结构化纪要
│           ├── 会议纪要.docx                    可直接在手机/电脑打开或打印
│           └── info.json                       设备、时长、sha256、文档 id 等元数据
└── documents/
    └── 2026/2026-12/                         通过 POST /api/documents 创建的普通文档
        ├── 标题.md
        └── 标题.docx
```

- 应用任务先归档 WAV，再写转写、纪要；任何一步归档失败只记日志，不影响任务本身（`/api/tasks/{id}` 的 `result.archive_dir` 返回实际目录）。
- 归档目录只增不自动删：在网关删除文件/文档不会删归档，方便在飞牛上自行管理（移走、清理、备份）。设备端删除录音也只删 SD 卡上的副本，NAS 归档不受影响。
- 录音目录先按设备时间名创建（如 `20261230_1012`），LLM 生成纪要标题后会补上主题（如 `20261230_1012_项目周会`），之后 `info.json` 与任务结果里的 `archive_dir` 都指向新目录。
- 已有旧目录自动补主题：网关每次启动会扫描 `archive/recordings/*/*/*/info.json`，按 `minutes_title` 重命名并同步数据库（幂等，无需手动执行）；也可以手动跑 `docker compose exec gateway python -m app.rename_archive`。
- 修改 `ARCHIVE_HOST_DIR` 后需要 `docker compose up -d`（卷变了会重建容器）；只改 `app/` 代码则 `docker compose restart gateway` 即可（`app/` 是挂载进去的）。

## 本地开发

无需任何密钥即可跑通协议（mock）：

```bash
DATA_DIR=./.testdata ASR_PROVIDER=mock LLM_PROVIDER=mock TTS_PROVIDER=mock \
WS_TOKEN=testtoken PUBLIC_BASE_URL=http://127.0.0.1:18000 \
python -m uvicorn app.main:app --host 127.0.0.1 --port 18000

python scripts/test_dialog.py
python scripts/smoke_test.py --base http://127.0.0.1:18000 --token testtoken
```

`smoke_test.py` 在缺少 PyAV 的机器上会跳过音频回合，其余（/config、hello、空音频提示、待办、上传、转写任务、纪要导出）仍会验证。

## 环境变量速查

见 `.env.example`。关键项：`PUBLIC_BASE_URL`、`WS_TOKEN`、`ALLOWED_DEVICE_IDS`、`LLM_API_KEY`、`LLM_MODEL`、`ASR_MODEL`、`TTS_VOICE`、`MAX_UPLOAD_MB`、`HISTORY_TURNS`、`ARCHIVE_HOST_DIR`/`ARCHIVE_DIR`、`NEWS_API_BASE`。`LLM_PROVIDER/ASR_PROVIDER/TTS_PROVIDER=mock` 可无密钥调试。


## 微信读书（并入网关，不新增容器）

代码位于 `app/weread/`，登录态、书架同步、章节下载与 EPUB 打包都在 NAS 完成；固件只拉现成 JSON 与 EPUB。

- 管理页：`https://<网关域名>/weread`（需要 `ADMIN_TOKEN` 或 `WEREAD_ADMIN_TOKEN`）：
  - 查看登录态、书架数、缓存占用；
  - 生成扫码登录链接/查询登录状态、退出登录（清理书架与 EPUB 缓存）；
  - 备用：粘贴浏览器 Cookie（含 `wr_vid`、`wr_skey`、`wr_rt`）导入并验证；
  - 查看/清空 NAS 侧 EPUB 与封面缓存。
- 设备接口（固件自动调用，无需管理令牌）：
  - `GET /api/weread/status` 登录与缓存状态；
  - `POST /api/weread/login/qr`、`GET /api/weread/login/qr/{uid}` 扫码登录；
  - `GET /api/weread/shelf?refresh=1` 书架（含 `prepared` 状态）；
  - `GET /api/weread/books/{id}/detail`、`GET /api/weread/books/{id}/status`；
  - `POST /api/weread/books/{id}/prepare` 触发整本准备（串行、后台任务）；
  - `GET /api/weread/books/{id}/file` 下载现成 EPUB（支持 Range）；
  - `GET /api/weread/books/{id}/cover` 封面缓存。
- 缓存策略：书架只存元数据；书城/搜索本版未接入。设备点击下载才准备正文，单个任务串行；临时工作目录完成即清理；EPUB 缓存按 `WEREAD_CACHE_MAX_MB`（默认 512）LRU 淘汰，同一时间至少保留最近一本；封面按 `WEREAD_COVER_CACHE_MAX_MB`（默认 50）LRU 清理。
- 正文处理：分片校验 MD5、逆字符交换、Base64Url 解码、XHTML 白名单清洗、可选正文图片（`WEREAD_EMBED_IMAGES=1`，`WEREAD_MAX_IMAGES` 上限）；输出 stored EPUB 3（含 `dc:creator`、封面、目录）。账号无完整权限时返回“暂无完整阅读权限”，不绕过 DRM/付费墙。
- 依赖未新增（使用 `httpx`）；同步代码后 `docker compose restart gateway` 即可。

## 公众号阅读（并入网关 app/mp，不新增容器）

订阅方式：**在微信读书 App 里搜索并「加入书架」公众号**。关注的公众号会出现在微读书架，`bookId` 形如 `MP_WXS_<biz>`；NAS 复用现成 `/web/shelf/sync` 识别它们，关注即订阅。

- 管理页：`https://<网关域名>/mp`（需要 `ADMIN_TOKEN` / `WEREAD_ADMIN_TOKEN`）：账号列表、启停同步、立即同步、清空正文/图片/头像缓存、查看风控冷却状态。
- 设备接口（只读，无需管理令牌）：
  - `GET /api/mp/status` 登录/同步/风控状态（`syncing`、`cooldown_until`、`last_error`）
  - `GET /api/mp/accounts` 已关注公众号列表（头像、文章数、最近更新时间）
  - `GET /api/mp/accounts/{mp_id}/articles?limit=&before=` 某号往期文章（时间倒序）
  - `GET /api/mp/articles/latest?limit=` 全部公众号聚合流
  - `GET /api/mp/articles/{article_id}` 文章正文 `blocks`（`paragraph/heading/list/quote/image`，与今日头条同构）
  - `GET /api/mp/covers/{mp_id}` 公众号头像；`GET /api/mp/img/{article_id}/{index}` 正文图（NAS 缓存的灰度 JPEG）
- 数据来源（微信读书，2027-01-01 实测）：
  - 往期列表 `GET /web/mp/articles?bookId=MP_WXS_xxx&offset=<分组偏移>`：一页 20 个群发分组、约 50 篇；`offset` 是**已跳过的分组数**（下一页 = offset + 本页组数）。
  - 正文 `GET /web/mp/content?reviewId=MP_WXS_xxx_WR...`，取 HTML 后清洗成 blocks；图片带 `Referer: https://mp.weixin.qq.com/` 下载、转灰度、限宽（`MP_IMAGE_WIDTH`）并压到 `MP_IMAGE_MAX_KB`。
  - 列表接口会风控：`errcode -2041`（社区实测：账号被限制「公众号文章列表」接口，登录/书架正常；解除靠手机微信读书 App 打开该号文章过滑动验证，或等 24h 左右自然过期）。命中后进入全局冷却，冷却期内不发请求；冷却按 `MP_COOLDOWN_MIN`（默认 240 分钟）**指数退避**（4h→8h→16h→24h 封顶），成功一次清零；默认同步间隔 `MP_SYNC_INTERVAL_MIN=240`（每号每天约 6 次列表请求，社区安全线约 20 次/天）；单号每轮最多翻 2 页。`/api/mp/status` 与管理页显示恢复时间；`-2012/-2010` 视为登录失效，去 `/weread` 重新扫码。正文接口 `/web/mp/content` 也可能被拦：HTTP 200 却返回 HTML 验证页（正文报错会注明「返回验证页」），此时按风控处理并进入 30 分钟正文冷却（期间点开文章不再请求上游），抓取成功即清零；网关日志会记录该响应头部（`mp non-json response`）便于定位。
  - **列表兜底（cover 增量）**：新版微信读书已逐步废弃 `/web/mp/articles`（社区实测恒 -2041）。列表接口失败时自动降级为 `GET /api/mp/cover?bookId=`（每号每轮 1 个请求，只返回最新一篇）；cover 发现新文章则入库并正常预取，cover 也失败才进入全局退避。cover 响应不带发布时间，入库先用采集时刻，列表恢复后自动覆盖为真实时间。
  - **正文预取**：每轮同步后顺带预抓本轮新文章的正文（最新优先，`MP_PREFETCH_PER_ROUND` 默认 6 篇上限，0 关闭）；点开一篇成功后后台预取同号接下来 2 篇（`MP_PREFETCH_NEXT`，0 关闭）。预取走同一节流与正文冷却，遇到风控自动停。日常阅读由此基本「打开即读」，不再落在风控窗口里。
  - 环境变量（均有默认值）：`MP_ENABLED`、`MP_SYNC_INTERVAL_MIN`、`MP_ARTICLES_PER_ACCOUNT`、`MP_MAX_ACCOUNTS`、`MP_REQUEST_DELAY_MS`（默认 2000）、`MP_COOLDOWN_MIN`、`MP_PREFETCH_PER_ROUND`（默认 6）、`MP_PREFETCH_NEXT`（默认 2）、`MP_CONTENT_CACHE_MB`、`MP_COVER_CACHE_MB`、`MP_MAX_IMAGES_PER_ARTICLE`、`MP_IMAGE_MAX_KB`、`MP_IMAGE_WIDTH`。
- 依赖：新增 `pillow`（图片转灰度/压缩）——**需要 `docker compose up -d --build` 重建镜像**；只改代码不重建时图片会原样透传（仍可用）。
- 离线测试：`python scripts/test_mp.py`（响应解析、HTML 清洗、分页同步/去重/截断、错误码映射）。
- M0 探测入口（排查用）：`GET /api/mp/probe?token=<ADMIN_TOKEN>&pages=1&skip_search=1`。

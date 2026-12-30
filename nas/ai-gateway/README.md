# Metalio AI Gateway（N0–N2）

自建 AI 后端，部署在飞牛 NAS。设备只做终端（采音、播放、显示 A2UI、上传文件），能力全部在网关侧实现并可扩展。

已实现链路：

| 阶段 | 内容 |
|---|---|
| N0 语音问答 | `POST /config` 下发 WebSocket 配置；`WSS /ws` 兼容固件协议 v1（hello / listen / 裸 Opus 帧 / stt / tts / abort）；流式 ASR → LLM（可调工具）→ 逐句 TTS（edge-tts）→ A2UI 文本 |
| N1 待办 | `/api/checklist/items` 完整 CRUD（符合固件字段约束）+ LLM 工具 add/list/complete/delete；固件端每轮回答结束与进入待办页自动刷新缓存 |
| N2 录音纪要 | 分片断点上传 `POST /api/files/upload/init` → `PUT .../{id}?offset=` → `POST .../complete`；后台任务转写（faster-whisper）→ 生成 `transcript` 文档 + LLM 生成 `minutes` 纪要文档（可导出 md/txt/docx） |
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
│   ├── recordings.py      录音任务：WAV → 转写文档 → 纪要文档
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
```

2. 启动：

```bash
docker compose up -d --build
docker compose logs -f gateway
```

首次启动会按 `ASR_MODEL`（默认 `small`，CPU int8）下载 faster-whisper 模型到 `data/models/whisper`。国内网络已默认 `HF_ENDPOINT=https://hf-mirror.com`；下载失败时语音问答仍可用（ASR 启动会失败），但录音转写任务会报错，日志可查。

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

验收：设备联网后进入「助手」页，按住说话松手，应看到「你：…」与回答文字并听到语音；说「明天九点提醒我交电费」，退出助手页进入待办页（或停留助手页等待自动刷新提示）可见新增待办。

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
- 网关 → 设备：`stt`（A2UI）、`tts start / sentence_start(A2UI) / stop`、二进制 Opus 帧
- 每句回答：`sentence_start` 下发一句 A2UI 文本，随后发送该句的 Opus 音频帧
- 打断（新 `listen start` 或 `abort`）：取消当前 LLM 流与 TTS 发送
- 音频 < 0.3s：「没听清，请再说一次。」；ASR/LLM 异常：A2UI 错误提示，不静默

### 待办

- `GET /api/checklist/items` → `{"code":0,"msg":"","data":[{id,title,planDate,planTime,status}]}`
- `POST /api/checklist/items` `{title, planDate?, planTime?, status?}`（也接受口语 `明天`/`9点`）
- `POST /api/checklist/items/{id}/complete`、`DELETE /api/checklist/items/{id}`

### 设备文件（可扩展终端能力）

分片上传：

1. `POST /api/files/upload/init`，头 `X-Device-Id` 或 body `device_id`，body `{kind,name,size,sha256?,duration_ms?,meta?}` → `{upload_id, offset, chunk_size}`
2. `PUT /api/files/upload/{upload_id}?offset=<bytes>`，原始二进制分片（≤ 8MB，默认 1MB 一片，可断点续传）
3. `POST /api/files/upload/{upload_id}/complete` → 文件登记并返回 `{id, kind, ..., task_id?}`；`kind=recording` 自动创建转写任务

其他：`GET /api/files?device_id=&kind=`、`GET /api/files/{id}`、`GET /api/files/{id}/download`、`DELETE /api/files/{id}`。

**扩展方式**：新终端功能（笔记、截图、导出文档…）只需以新的 `kind` 上传，AI 的 `list_device_files(kind=…)` / `get_device_file(id)` 即可读取；需要给模型新增语义化工具时在 `builtin_tools.py` 注册一个 `ToolSpec`。

### 任务与文档

- `GET /api/tasks?device_id=`、`GET /api/tasks/{id}` → `{status: queued|running|done|failed, progress, message, result}`；录音任务 `result` 含 `transcript_document_id`、`minutes_document_id`
- `GET /api/documents?device_id=&source=minutes|transcript`、`GET /api/documents/{id}`
- `GET /api/documents/{id}/export?format=md|txt|docx`
- `POST /api/documents` `{device_id?, source?, title, blocks:[{type: heading|paragraph|bullets|numbered,...}], meta?}`

Document 是统一产物模型：新闻、待办导出、纪要、转写都是 `{title, blocks[]}`，后续打印（N3）只需 `Document → PDF → IPP` 一个渲染器。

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

见 `.env.example`。关键项：`PUBLIC_BASE_URL`、`WS_TOKEN`、`ALLOWED_DEVICE_IDS`、`LLM_API_KEY`、`LLM_MODEL`、`ASR_MODEL`、`TTS_VOICE`、`MAX_UPLOAD_MB`、`HISTORY_TURNS`。`LLM_PROVIDER/ASR_PROVIDER/TTS_PROVIDER=mock` 可无密钥调试。

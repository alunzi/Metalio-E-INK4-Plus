# 今日头条 NAS 服务（news）

配合规划文档：[`docs/20261229_01-今日头条功能与NAS服务规划.md`](../../docs/20261229_01-今日头条功能与NAS服务规划.md)

- 每天定时抓取 RSS → 抽取正文与候选配图 → 去重选条 → 在线 AI（OpenAI 兼容）重排为图文档 → 压缩配图 → 原子发布 `out/today.json`。
- 供设备「今日头条」应用拉取：`GET /api/news/today`、`GET /news/img/<file>`。
- AI 未配置或调用失败时自动回退规则排版，仍然有可读内容。

## 目录

```text
nas/news/
├─ Dockerfile / docker-compose.yml / requirements.txt
├─ .env.example              # 复制为 .env 后修改
├─ config/sources.yaml       # 新闻源与分类配额
├─ app/                      # FastAPI + APScheduler 服务代码
├─ sample/today.example.json # 契约样例（联调用）
├─ data/  out/               # 运行时生成（news.db、today.json、images、archive）
```

## 部署到 fnOS（NAS）

所有容器配置在 `/vol1/1000/docker`，本目录对应 `/vol1/1000/docker/news`：

```bash
# 1. 把仓库 nas/news 目录复制到 NAS（下例为示例路径）
#    /vol1/1000/docker/news
cd /vol1/1000/docker/news

# 2. 生成配置，填入 AI_API_KEY 等
cp .env.example .env
chmod 600 .env
vi .env

# 3. 启动（默认只起 news 容器，监听 8080）
docker compose up -d --build

# 4. 如需 RSSHub 路由源（澎湃/36氪/财新等），再启用 profile
docker compose --profile rsshub up -d
```

验证：

```bash
curl -s http://192.168.31.118:8080/api/news/health | python3 -m json.tool
curl -s -X POST http://192.168.31.118:8080/api/news/refresh -H "X-Admin-Token: <你的token>"
curl -s http://192.168.31.118:8080/api/news/today | python3 -m json.tool | head -40
```

设备端把 `cloudzao_news_today_url` 指向 `http://192.168.31.118:8080/api/news/today` 即可；接口返回的图片 URL 由 `NEWS_PUBLIC_BASE_URL` 拼出，需保证设备能访问这个基址。

## 外网访问（可选）

NAS 已有 Nginx Proxy Manager（`http://192.168.31.118:10081`）：

1. 新建 Proxy Host：Domain 填 `news.<你的域名>`，Forward 到 `192.168.31.118:8080`，Scheme `http`。
2. 在 SSL 页签申请 Let's Encrypt 证书并开启 Force SSL。
3. 把 `.env` 的 `NEWS_PUBLIC_BASE_URL` 改成 `https://news.<你的域名>` 再重启，同时固件端点改成 HTTPS（固件使用公共 CA，自签证书不可用）。

## 环境变量

见 `.env.example`。要点：

- `AI_BASE_URL / AI_API_KEY / AI_MODEL`：任意 OpenAI Chat Completions 兼容服务；默认 DeepSeek。
- `AI_JSON_MODE`：服务不支持 `response_format={"type":"json_object"}` 时设 `false`。
- `AI_TEMPERATURE`：推理模型不接受 `temperature` 字段时留空（不发送该字段），一般对话模型保持 `0.3` 左右即可。
- `NEWS_CRON`：默认 `30 6 * * *`（每天 06:30，`NEWS_TZ` 时区）。
- `NEWS_PUBLIC_BASE_URL`：拼 `cover.url` 与正文图片 URL。
- `ADMIN_TOKEN`：`POST /api/news/refresh` 的 `X-Admin-Token`；留空则不校验（仅内网使用）。

## 接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/news/today` | 当天内容；无当期版本返回 503 `{"error":"no_edition"}` |
| GET | `/news/img/{file}` | 配图 JPEG（`Cache-Control: public, max-age=86400`） |
| POST | `/api/news/refresh` | 手动触发一次生成，202 / 409 busy / 401 token |
| GET | `/api/news/health` | 当前版本、最近一次运行、AI 配置状态 |
| GET | `/api/news/archive/{date}/today.json` | 归档（保留 `NEWS_RETENTION_DAYS` 天） |

## 运维与排错

- 看最近一次运行：`GET /api/news/health` 的 `last_run.summary`（含 `fetched/selected/ai_items/fallback_items/fetch_errors`）与 `last_run.error`。
- 某源失败不影响整轮；源路由失效时改 `config/sources.yaml` 后 `docker compose restart news`。
- 全部源失败或可用条目 < 3 时不覆盖旧 `today.json`，保留上一版。
- 日志：`docker logs -f news`。

## 本地语法检查（无需装依赖）

```bash
python3 -m compileall nas/news/app
```

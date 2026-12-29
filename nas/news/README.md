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

设备端把 `cloudzao_news_today_url` 指向对外地址（如 `https://news.<域名>:<高位端口>/api/news/today`，内网联调为 `http://192.168.31.118:8080/api/news/today`）；接口返回的图片 URL 由 `NEWS_PUBLIC_BASE_URL` 拼出，必须写成设备真实可达的基址（外网部署就填公网 HTTPS 地址，含端口）。

## 外网访问（公网域名 + 高位端口 + Aliyun DNS-01）

80/443 不能用、设备又不在家庭局域网时，走 NAS 上已有的 Nginx Proxy Manager（NPM）：

1. **DNS**：DDNS 沿用 fnOS 内置 DDNS 更新的主机（如 `fn.<域名>`，阿里云 DNS）。在阿里云 DNS 新增 `news` 记录：类型 `CNAME`，值 `fn.<域名>`，TTL 600（与现有其他子域同款）。
2. **端口**：确认 NPM 容器把 HTTPS 映射到了某个宿主高位端口（例如 `8443:443`，`docker-compose.yml` 里的 ports），路由器把同一个高位 TCP 端口转发到 NAS（如 `8443 → 192.168.31.118:8443`）。不需要映射 80/443/8080。
3. **证书**（DNS-01，不依赖 80 端口）：NPM → SSL Certificates → Add SSL Certificate → Let's Encrypt：
   - Domain Names：`*. <域名>`（通配，后续 `ai.<域名>` 也能用）或 `news.<域名>`；
   - 勾选 **Use a DNS Challenge**，DNS Provider 选 **Aliyun**；
   - Credentials 填阿里云 RAM 子账号（建议只授 DNS 权限）的 AccessKey：
     ```ini
     dns_aliyun_access_key = <AccessKey ID>
     dns_aliyun_access_key_secret = <AccessKey Secret>
     ```
   - Propagation seconds 保持默认或 60–120，保存后等证书变为 issued。
4. **反代**：NPM → Hosts → Proxy Hosts → Add Proxy Host：
   - Domain Names：`news.<域名>`；Scheme `http`；Forward Hostname/IP `192.168.31.118`；Forward Port `8080`；勾选 Block Common Exploits。
   - SSL 页签选择上一步的证书，打开 Force SSL、HTTP/2 Support。
   - 后续 `ai.<域名>` 同理指向 `192.168.31.118:8000`，且必须打开 **Websockets Support**。
5. **配置**：`.env` 设 `NEWS_PUBLIC_BASE_URL=https://news.<域名>:<高位端口>`（带端口、不带结尾斜杠），`ADMIN_TOKEN` 必须非空；`docker compose up -d` 重启。
6. **验证**（用手机流量或外网机器，不要连家里 Wi-Fi）：
   ```bash
   curl -s https://news.<域名>:<高位端口>/api/news/health
   curl -s -X POST https://news.<域名>:<高位端口>/api/news/refresh -H "X-Admin-Token: <token>"
   curl -s https://news.<域名>:<高位端口>/api/news/today | head -c 400
   ```

固件端点写公网地址（含端口）：`https://news.<域名>:<高位端口>/api/news/today`。NPM 管理口（10081）不要映射到公网；NPM 证书自动续期同样走 DNS-01。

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

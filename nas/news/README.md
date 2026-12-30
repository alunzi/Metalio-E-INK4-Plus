# 今日头条 NAS 服务（news）

配合规划与设计文档：
[`docs/20261229_01-今日头条功能与NAS服务规划.md`](../../docs/20261229_01-今日头条功能与NAS服务规划.md)、
[`docs/20261229_03-今日头条列表与数据架构重设计.md`](../../docs/20261229_03-今日头条列表与数据架构重设计.md)

- 每天定时抓取 RSS → 抽取正文与候选配图 → 去重选条（默认 120 条）→ 在线 AI 精排前 40 条、其余规则摘要 → 生成缩略图与正文图 → 原子发布。
- 数据契约 v2（固件用）：轻索引 `index.json`、按需正文 `articles/<id>.json`、往期 `archive/<date>/index.json` + `archive.json`、缩略图与正文图。
- 兼容 v1 `today.json`（前 30 条含正文），供 M0 固件继续读取。
- AI 未配置或调用失败时自动回退规则排版，仍然有可读内容。
- 往期保留 `NEWS_ARCHIVE_DAYS` 天（默认 7），过期自动删除归档、正文、图片与数据库记录。

## 目录

```text
nas/news/
├─ Dockerfile / docker-compose.yml / requirements.txt
├─ .env.example              # 复制为 .env 后修改
├─ config/sources.yaml       # 新闻源与分类配额
├─ app/                      # FastAPI + APScheduler 服务代码
├─ sample/today.example.json # 契约样例（联调用）
├─ data/  out/               # 运行时生成（news.db、today.json、index.json、articles/、archive/、images/）
```

## 部署到 fnOS（NAS）

所有容器配置在 `/vol1/1000/docker`，本目录对应 `/vol1/1000/docker/news`。

### 方式 A：fnOS 桌面操作（无 SSH）

1. **准备文件**：下载仓库的 `nas/news` 目录（约 130 KB），例如用 <https://download-directory.github.io/?url=https://github.com/alunzi/Metalio-E-INK4-Plus/tree/main/nas/news>，或下载仓库 zip 解压后取 `nas/news` 文件夹。
2. **上传**：fnOS 网页「文件管理」进入 `/vol1/1000/docker`，上传 zip 后右键解压（或直接上传文件夹），确认目录为 `/vol1/1000/docker/news/`，内有 `docker-compose.yml`、`Dockerfile`、`app/`、`config/`、`.env.example`。
3. **编辑 `.env`**：文件管理右上角打开「显示隐藏文件」→ 右键 `.env.example` 复制/重命名为 `.env` → 用内置文本编辑器打开，至少改：
   - `NEWS_PUBLIC_BASE_URL=https://news.<域名>:<高位端口>`（外网部署必须带 https 和端口）
   - `ADMIN_TOKEN=<随机长串>`（`POST /api/news/refresh` 校验用）
   - `AI_API_KEY=<key>`（不填则纯规则排版，仍可先跑通链路）
4. **创建 Compose 项目**：fnOS 桌面打开「Docker」→ 左侧「Compose」→ 右上角「新增项目」：
   - 项目名称：`news`
   - 路径：`/vol1/1000/docker/news`
   - 来源：选「上传 compose 脚本」选该目录下的 `docker-compose.yml`；或选「创建 docker-compose.yml」把文件全文粘进去
   - 勾选「创建项目后立即启动」→ 确认，等待镜像构建（`python:3.12-slim` + pip 依赖，首次约 2–5 分钟）。
5. **验证**：容器列表里 `news` 为运行中/健康；浏览器打开 `http://192.168.31.118:8080/api/news/health` 或公网 `https://news.<域名>:<高位端口>/api/news/health`。
   - 已过 `NEWS_CRON` 且当天没有版本时，启动会自动补跑一次（约 1–2 分钟），`/api/news/health` 的 `last_run.status` 从 `running` 变 `ok` 后 `/api/news/today` 就有内容。
   - 想重跑：在 Docker「容器」里点 `news` 的「重启」（仍缺当天版本会再次补跑），或用下方 curl `refresh`。
6. **RSSHub（可选，后期再加）**：默认只起 `news`；直连源已够用（中国新闻网要闻/国内/国际/财经/体育/健康、IT之家、少数派、爱范儿、虎嗅，每日目标 120 条、AI 精排前 40 条）。需要澎湃/36氪/财新时，在 `config/sources.yaml` 去掉对应项的 `enabled: false`，并在项目编辑里删掉 `rsshub`、`redis` 两个服务的 `profiles` 行后重启（会拉取 chromium 版 RSSHub，镜像较大）。

### 方式 B：SSH 命令行

```bash
cd /vol1/1000/docker/news
cp .env.example .env && chmod 600 .env
vi .env                       # 填 NEWS_PUBLIC_BASE_URL / ADMIN_TOKEN / AI_API_KEY

docker compose up -d --build  # 默认只起 news，监听 8080
docker compose --profile rsshub up -d   # 需要 RSSHub 路由源时再启用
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
   - Domain Names：`*.<域名>`（通配，后续 `ai.<域名>` 也能用）或 `news.<域名>`；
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
- `NEWS_PUBLIC_BASE_URL`：拼图片 URL（`thumb.url`、`cover.url`、正文图片）。
- `NEWS_MAX_ITEMS`（默认 120，上限 300）：每日整版条数上限；实际条数受源容量影响。
- `NEWS_AI_MAX_ITEMS`（默认 40）：按 `score` 取前 N 条走在线 AI，其余用规则摘要（`ai: false`）。
- `NEWS_THUMB_WIDTH` / `NEWS_THUMB_MAX_KB`（默认 320 / 30）：列表缩略图（4:3 裁剪）；正文图见 `NEWS_IMAGE_WIDTH` / `NEWS_IMAGE_MAX_KB`。
- `NEWS_ARCHIVE_DAYS`（默认 7，1–30）：往期保留天数（含今天），过期清理；旧变量 `NEWS_RETENTION_DAYS` 仍兼容读取。
- `NEWS_EXTRACT_CONCURRENCY` / `NEWS_IMAGE_CONCURRENCY` / `AI_CONCURRENCY`：默认 8 / 4 / 6。
- `ADMIN_TOKEN`：`POST /api/news/refresh` 的 `X-Admin-Token`；留空则不校验（仅内网使用）。设备端今日头条页右上角「重新抓取」会用固件内置令牌（`cloudzao_endpoints.c` 的 `cloudzao_news_admin_token`，当前为 `6608646b635d051a35d574423bc52da4`）调用该接口，**修改 `.env` 后需 `docker compose up -d` 重建容器生效**；换令牌时两端同步改。

## 接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/news/today` | v1 当天内容（前 30 条含 blocks，M0 固件用）；无当期版本返回 503 `{"error":"no_edition"}` |
| GET | `/api/news/edition/{date}/index.json` | v2 轻索引（无 blocks）；`{date}` 可为 `today` 或 `YYYY-MM-DD` |
| GET | `/api/news/article/{id}.json` | v2 单篇正文；`id` 形如 `20261229-001` |
| GET | `/api/news/archive` | v2 往期日期列表 `{"dates":[{date,updated_at,total}]}`，倒序，仅保留 `NEWS_ARCHIVE_DAYS` 天内 |
| GET | `/news/img/{file}` | 配图 JPEG：`<id>-thumb.jpg` 缩略图、`<id>-0.jpg` 正文图（`Cache-Control: public, max-age=86400`） |
| POST | `/api/news/refresh` | 手动触发一次生成，202 / 409 busy / 401 token |
| GET | `/api/news/health` | 当前版本、最近一次运行、AI 配置状态、保留策略 |
| GET | `/api/news/archive/{date}/today.json` | v1 归档（兼容） |

## 运维与排错

- 看最近一次运行：`GET /api/news/health` 的 `last_run.summary`（含 `fetched/selected/ai_eligible/ai_items/fallback_items/fetch_errors`、`bytes`/`today_bytes`）与 `last_run.error`。
- 某源失败不影响整轮；源路由失效时改 `config/sources.yaml` 后 `docker compose restart news`。
- 全部源失败或可用条目 < 3 时不覆盖旧版本，保留上一版。
- 整版耗时随条数增长（120 条约 2–4 分钟，抽取并发 8 / AI 并发 6 / 图片并发 4）；失败或超时可下调 `NEWS_MAX_ITEMS`、`NEWS_AI_MAX_ITEMS`。
- 往期清理在每次发布成功后执行（手动 `refresh` 也会顺带清理），失败只记日志不中断发布；空间不足时先查 `out/archive`、`out/articles`、`out/images` 的旧日期文件。
- 日志：`docker logs -f news`。

## 本地语法检查（无需装依赖）

```bash
python3 -m compileall nas/news/app
```

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

#include "mp_types.h"

using MpAccountsPtr = std::shared_ptr<const MpAccounts>;
using MpArticleListPtr = std::shared_ptr<const MpArticleList>;
using MpContentPtr = std::shared_ptr<const MpContent>;

// 请求结果状态：completed 置位后可读；app_code 映射 NAS 返回：
// 429 风控冷却（retry_after 秒）/ 401 微信读书登录失效 / 404 内容不存在 / 0 其他。
struct MpAccountsState {
    std::atomic<bool> completed{false};
    bool ok = false;
    int http_status = 0;
    int app_code = 0;
    int retry_after = 0;
    char error[96] = {};
};
using MpAccountsRequest = std::shared_ptr<MpAccountsState>;

struct MpArticleListState {
    std::atomic<bool> completed{false};
    bool ok = false;
    int http_status = 0;
    int app_code = 0;
    int retry_after = 0;
    char error[96] = {};
    char mp_id[24] = {};
    MpArticleListPtr list;
};
using MpArticleListRequest = std::shared_ptr<MpArticleListState>;

struct MpContentState {
    std::atomic<bool> completed{false};
    bool ok = false;
    int http_status = 0;
    int app_code = 0;
    int retry_after = 0;
    char error[96] = {};
    char id[128] = {};
    MpContentPtr content;
};
using MpContentRequest = std::shared_ptr<MpContentState>;

// ---------------------------------------------------------------- 账号列表
/** @brief 当前账号快照（PSRAM），未加载返回空。 */
MpAccountsPtr MpAccountsSnapshot();

/** @brief 账号快照版本号，网络刷新成功或 SD 缓存载入后递增。 */
uint32_t MpAccountsRevision();

/** @brief 首次调用读 SD 缓存 mp/accounts.json（幂等；已有快照不覆盖）。 */
void MpAccountsLoadCache();

/** @brief 是否已有在途账号刷新。 */
bool MpAccountsBusy();

/** @brief 异步刷新账号列表 GET /api/mp/accounts；同一时刻仅一个请求，返回空表示仍在途。 */
MpAccountsRequest MpAccountsRefresh();

// ---------------------------------------------------------------- 往期文章
/** @brief 异步加载某公众号往期文章：force_network=false 先读 SD 缓存，缺缓存/强制时请求 NAS。 */
MpArticleListRequest MpArticlesLoad(const char* mp_id, bool force_network);

// ------------------------------------------------------------------ 正文
/** @brief 异步加载正文：先 SD 缓存 mp/content/<id>.json，缺缓存时请求 NAS 并落盘。 */
MpContentRequest MpContentLoad(const char* article_id);

// ---------------------------------------------------------------- 已读状态
/** @brief 幂等载入 SD 已读列表（mp/read.json）。 */
void MpReadEnsureLoaded();
bool MpIsRead(const char* article_id);
/** @brief 标记已读并落盘（只保存 id 列表，超上限淘汰最旧）。 */
void MpMarkRead(const char* article_id);
